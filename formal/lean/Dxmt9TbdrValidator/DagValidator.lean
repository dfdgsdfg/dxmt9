import Dxmt9TbdrValidator.TbdrLang

/-!
# Certified Validator for `ChunkPassDag` Backward Liveness (`Dxmt9TbdrValidator.DagValidator`)

Independently recomputes `runBackwardLiveness()` over `DagTrace` and verifies
that every pass and pending-clear-flush event's claimed discard/defer/liveness
hints match the reference liveness calculation exactly.
-/

namespace Dxmt9TbdrValidator

structure TrackedLiveState where
  handle : Nat
  owningId : Nat
  crossFrameDiscardMask : Nat
  liveMask : Nat
  deriving Repr, DecidableEq, Inhabited

structure ExpectedEventHints where
  colorDiscardMask : Nat := 0
  deferColorStoreMask : Nat := 0
  dsDiscardMask : Nat := 0
  deferDsStore : Bool := false
  postEventLiveColorBitset : Nat := 0
  flushLiveAspects : Nat := 0x7
  flushLiveColorMask : Nat := 0xf
  deriving Repr, DecidableEq, Inhabited

/-- Matches `computePassColorStripMask` (`dxmt9_direct_wire_predicates.hpp`). -/
def refComputePassColorStripMask
    (tbdr hintsValid : Bool)
    (presentColorMask writtenColorMask clearedColorMask : Nat)
    (hasDsAttachment : Bool) : Nat :=
  if !tbdr || !hintsValid then 0
  else
    let present := presentColorMask &&& 0xf
    let active := present &&& ((writtenColorMask ||| clearedColorMask) &&& 0xf)
    let strip := present &&& (0xf ^^^ active)
    if !hasDsAttachment && active == 0 && strip != 0 then
      -- Clear the lowest set bit of `strip`.
      let keepBit := strip &&& (strip &&& (0x10 - strip))
      strip &&& (0xf ^^^ keepBit)
    else
      strip

def refIsAliasedAttachment (ev : DagEventTrace) (owningId : Nat) : Bool :=
  if owningId == 0 then false
  else
    let rtCount := (ev.rtOwningTex.take 4).foldl (fun acc id => if id == owningId then acc + 1 else acc) 0
    let dsCount := if ev.dsOwningTex == owningId then 1 else 0
    rtCount + dsCount > 1

private def setAllLive (st : List TrackedLiveState) : List TrackedLiveState :=
  st.map (fun s => { s with liveMask := 0xf })

private def setLiveByOwningId (st : List TrackedLiveState) (owningId mask : Nat) : List TrackedLiveState :=
  if owningId == 0 then st
  else st.map (fun s => if s.owningId == owningId then { s with liveMask := s.liveMask ||| mask } else s)

private def clearLiveByHandle (st : List TrackedLiveState) (handle mask : Nat) : List TrackedLiveState :=
  if handle == 0 then st
  else
    let inv := 0xf ^^^ (mask &&& 0xf)
    st.map (fun s => if s.handle == handle then { s with liveMask := s.liveMask &&& inv } else s)

private def getLiveByHandle (st : List TrackedLiveState) (handle : Nat) : Nat :=
  if handle == 0 then 0xf
  else
    match st.find? (fun s => s.handle == handle) with
    | some s => s.liveMask
    | none => 0xf

private def computePostColorLiveBitset (st : List TrackedLiveState) : Nat :=
  (st.zipIdx).foldl (fun acc (s, idx) =>
    if (s.liveMask &&& 1) != 0 then acc ||| (1 <<< idx) else acc) 0

private def computePresentColorMask (ev : DagEventTrace) : Nat :=
  ((ev.rtHandles.take 4).zipIdx).foldl (fun acc (h, idx) =>
    if h != 0 then acc ||| (1 <<< idx) else acc) 0

private def stepBackwardPassPreSample (stCont : List TrackedLiveState)
    (ev : DagEventTrace) (stripped : Nat) : List TrackedLiveState :=
  let st1 := (List.range 4).foldl (fun acc s =>
    let rtH := getNatAt ev.rtHandles s 0
    if rtH == 0 then acc
    else if (ev.pendingClearAspects &&& 1) != 0 || hasBit ev.fullOverwriteColorMask s then
      clearLiveByHandle acc rtH 9
    else if !hasBit stripped s || ev.openAtChunkEnd then
      setLiveByOwningId acc (getNatAt ev.rtOwningTex s 0) 1
    else acc) stCont
  let hasColorRt := (ev.rtHandles.take 4).any (· != 0)
  if ev.dsHandle == 0 then st1
  else
    let mayReadD := !hasColorRt || ev.openAtChunkEnd || ev.usesDepth
    let mayReadS := (!hasColorRt && !ev.usesDepth) || ev.openAtChunkEnd || ev.usesStencil
    let sD :=
      if (ev.pendingClearAspects &&& 2) != 0 || ev.fullOverwriteDepth then
        clearLiveByHandle st1 ev.dsHandle 2
      else if mayReadD then setLiveByOwningId st1 ev.dsOwningTex 2
      else st1
    if (ev.pendingClearAspects &&& 4) != 0 then clearLiveByHandle sD ev.dsHandle 4
    else if mayReadS then setLiveByOwningId sD ev.dsOwningTex 4
    else sD

def stepBackwardEvent (st : List TrackedLiveState) (ev : DagEventTrace) :
    List TrackedLiveState × ExpectedEventHints :=
  match ev.kind with
  | .present =>
    let st1 :=
      if !ev.presentSourceIsMsaa then
        setLiveByOwningId st ev.presentSourceOwningTex 1
      else if ev.discardBackbufferOnPresent && ev.presentSourceHandle != 0 then
        clearLiveByHandle st ev.presentSourceHandle 1
      else st
    let st2 :=
      if ev.discardDepthStencilOnPresent && ev.autoDsHandle != 0 then
        clearLiveByHandle st1 ev.autoDsHandle 6
      else st1
    let st2b :=
      if ev.presentSourceIsMsaa then
        setLiveByOwningId st2 ev.presentSourceOwningTex 0x8
      else st2
    let st3 := st2b.map fun t =>
      if t.crossFrameDiscardMask == 0 then t
      else
        let m0 := t.crossFrameDiscardMask &&& 0x7
        let m1 :=
          if !ev.presentSourceIsMsaa && ev.presentSourceOwningTex != 0 &&
              t.owningId == ev.presentSourceOwningTex then
            m0 &&& 6
          else m0
        { t with liveMask := t.liveMask &&& (0xf ^^^ m1) }
    (st3, {})
  | .barrier =>
    (setAllLive st, {})
  | .surfaceOp =>
    let st1 :=
      if ev.surfDstFullOverwrite && ev.surfDstHandle != 0 then
        clearLiveByHandle st ev.surfDstHandle 9
      else if ev.surfDstOwningTex != 0 then
        setLiveByOwningId st ev.surfDstOwningTex 0x7
      else st
    let st2 :=
      if ev.surfSrcOwningTex != 0 then
        setLiveByOwningId st1 ev.surfSrcOwningTex (if ev.surfSrcIsMsaaResolve then 0x8 else 0x7)
      else st1
    (st2, {})
  | .clear =>
    let st1 := (List.range 4).foldl (fun acc s =>
      let rtH := getNatAt ev.rtHandles s 0
      if rtH == 0 then acc
      else if (ev.clearPartialReadMask &&& 1) != 0 then
        setLiveByOwningId acc (getNatAt ev.rtOwningTex s 0) 1
      else if (ev.clearFullCoverageMask &&& 1) != 0 then
        clearLiveByHandle acc rtH 9
      else acc) st
    let st2 :=
      if ev.dsHandle == 0 then st1
      else
        let sD :=
          if (ev.clearPartialReadMask &&& 2) != 0 then
            setLiveByOwningId st1 ev.dsOwningTex 2
          else if (ev.clearFullCoverageMask &&& 2) != 0 then
            clearLiveByHandle st1 ev.dsHandle 2
          else st1
        if (ev.clearPartialReadMask &&& 4) != 0 then
          setLiveByOwningId sD ev.dsOwningTex 4
        else if (ev.clearFullCoverageMask &&& 4) != 0 then
          clearLiveByHandle sD ev.dsHandle 4
        else sD
    (st2, {})
  | .pendingClearFlush =>
    let (postLiveAspects0, postLiveColorMask) := (List.range 4).foldl (fun (pa, pm) s =>
      let rtH := getNatAt ev.rtHandles s 0
      let rtId := getNatAt ev.rtOwningTex s 0
      if rtH == 0 then (pa, pm)
      else if refIsAliasedAttachment ev rtId || (getLiveByHandle st rtH &&& 9) != 0 then
        (pa ||| 1, pm ||| (1 <<< s))
      else (pa, pm)) (0, 0)
    let postLiveAspects :=
      if ev.dsHandle == 0 then postLiveAspects0
      else
        let aliased := refIsAliasedAttachment ev ev.dsOwningTex
        let dsLive := getLiveByHandle st ev.dsHandle
        let p1 := if aliased || (dsLive &&& 2) != 0 then postLiveAspects0 ||| 2 else postLiveAspects0
        if aliased || (dsLive &&& 4) != 0 then p1 ||| 4 else p1
    let exp : ExpectedEventHints := {
      flushLiveAspects := postLiveAspects
      flushLiveColorMask := if (postLiveAspects &&& 1) != 0 then postLiveColorMask else 0
    }
    let st1 :=
      if (ev.pendingClearAspects &&& 1) != 0 then
        (List.range 4).foldl (fun acc s =>
          let rtH := getNatAt ev.rtHandles s 0
          if rtH != 0 then clearLiveByHandle acc rtH 9 else acc) st
      else st
    let st2 :=
      if ev.dsHandle != 0 then
        let sD := if (ev.pendingClearAspects &&& 2) != 0 then clearLiveByHandle st1 ev.dsHandle 2 else st1
        if (ev.pendingClearAspects &&& 4) != 0 then clearLiveByHandle sD ev.dsHandle 4 else sD
      else st1
    (st2, exp)
  | .pass =>
    let stCont :=
      if ev.continuesInLookahead || ev.continuesAfterQuery then
        let s1 := (ev.rtOwningTex.take 4).foldl (fun acc owner =>
          if owner != 0 then setLiveByOwningId acc owner 1 else acc) st
        if ev.dsOwningTex != 0 then setLiveByOwningId s1 ev.dsOwningTex 6 else s1
      else st
    let postColorLive := computePostColorLiveBitset stCont
    let presentColorMask := computePresentColorMask ev
    let dsAttached :=
      ev.dsHandle != 0 && (ev.usesDepth || ev.usesStencil || (ev.pendingClearAspects &&& 6) != 0)
    let clearedColorMask := if (ev.pendingClearAspects &&& 1) != 0 then presentColorMask else 0
    let stripped := refComputePassColorStripMask true true presentColorMask ev.colorWrittenMask clearedColorMask dsAttached
    let colorDiscard :=
      if ev.splitByPerN then 0
      else (List.range 4).foldl (fun acc s =>
        let rtH := getNatAt ev.rtHandles s 0
        let rtId := getNatAt ev.rtOwningTex s 0
        if rtH == 0 || hasBit stripped s || refIsAliasedAttachment ev rtId then acc
        else if (getLiveByHandle stCont rtH &&& 1) == 0 then acc ||| (1 <<< s) else acc) 0
    let dsDiscard :=
      if ev.splitByPerN || ev.dsHandle == 0 || refIsAliasedAttachment ev ev.dsOwningTex then 0
      else
        let dsLive := getLiveByHandle stCont ev.dsHandle
        let d0 := if (dsLive &&& 2) == 0 then 2 else 0
        if (dsLive &&& 4) == 0 then d0 ||| 4 else d0
    let deferDs :=
      !ev.splitByPerN && ev.dsHandle != 0 && (dsDiscard &&& 6) != 6 &&
      (ev.hitQuery || ev.openAtChunkEnd)
    let deferColor :=
      if ev.splitByPerN || !(ev.openAtChunkEnd || ev.hitQuery) then 0
      else (List.range 4).foldl (fun acc s =>
        let rtH := getNatAt ev.rtHandles s 0
        let rtId := getNatAt ev.rtOwningTex s 0
        if rtH == 0 || hasBit stripped s || refIsAliasedAttachment ev rtId then acc
        else if !hasBit colorDiscard s then acc ||| (1 <<< s) else acc) 0
    let exp : ExpectedEventHints := {
      colorDiscardMask := colorDiscard
      deferColorStoreMask := deferColor
      dsDiscardMask := dsDiscard
      deferDsStore := deferDs
      postEventLiveColorBitset := postColorLive
    }
    -- Pre-pass liveness propagation (reads/loads + sampled textures)
    let st2 := stepBackwardPassPreSample stCont ev stripped
    let st3 :=
      if ev.readsAllTextures then setAllLive st2
      else ev.sampledTexIds.foldl (fun acc sid => setLiveByOwningId acc sid 0x7) st2
    (st3, exp)

def refRunBackwardLiveness (tr : DagTrace) : List ExpectedEventHints :=
  let init : List TrackedLiveState :=
    tr.tracked.map (fun t => {
      handle := t.handle
      owningId := t.owningId
      crossFrameDiscardMask := t.crossFrameDiscardMask
      liveMask := 0xf
    })
  let (_, revHints) := tr.events.reverse.foldl
    (fun (st, acc) ev =>
      let (st', exp) := stepBackwardEvent st ev
      (st', exp :: acc))
    (init, [])
  revHints

def checkSingleDagEvent (idx : Nat) (ev : DagEventTrace) (exp : ExpectedEventHints) :
    Except String Unit :=
  match ev.kind with
  | .pass =>
    if !ev.claimedValid then
      .error s!"dag[{idx}]: pass hints marked invalid"
    else if ev.claimedColorDiscardMask != exp.colorDiscardMask then
      .error s!"dag[{idx}]: colorDiscardMask mismatch (got {ev.claimedColorDiscardMask}, exp {exp.colorDiscardMask})"
    else if ev.claimedDeferColorStoreMask != exp.deferColorStoreMask then
      .error s!"dag[{idx}]: deferColorStoreMask mismatch (got {ev.claimedDeferColorStoreMask}, exp {exp.deferColorStoreMask})"
    else if ev.claimedDsDiscardMask != exp.dsDiscardMask then
      .error s!"dag[{idx}]: dsDiscardMask mismatch (got {ev.claimedDsDiscardMask}, exp {exp.dsDiscardMask})"
    else if ev.claimedDeferDsStore != exp.deferDsStore then
      .error s!"dag[{idx}]: deferDsStore mismatch"
    else if ev.claimedPostEventLiveColorBitset != exp.postEventLiveColorBitset then
      .error s!"dag[{idx}]: postEventLiveColorBitset mismatch (got {ev.claimedPostEventLiveColorBitset}, exp {exp.postEventLiveColorBitset})"
    else
      .ok ()
  | .pendingClearFlush =>
    if ev.claimedFlushLiveAspects != exp.flushLiveAspects then
      .error s!"dag[{idx}]: flushLiveAspects mismatch (got {ev.claimedFlushLiveAspects}, exp {exp.flushLiveAspects})"
    else if ev.claimedFlushLiveColorMask != exp.flushLiveColorMask then
      .error s!"dag[{idx}]: flushLiveColorMask mismatch (got {ev.claimedFlushLiveColorMask}, exp {exp.flushLiveColorMask})"
    else
      .ok ()
  | _ => .ok ()

def dagEventsMatchRef (tr : DagTrace) : Bool :=
  let expected := refRunBackwardLiveness tr
  let pairs := tr.events.zip expected
  pairs.zipIdx.all fun ((ev, exp), idx) =>
    match checkSingleDagEvent idx ev exp with
    | .ok () => true
    | .error _ => false

private def checkAllDagEvents : List ((DagEventTrace × ExpectedEventHints) × Nat) → Except String Unit
  | [] => .ok ()
  | ((ev, exp), idx) :: rest =>
    match checkSingleDagEvent idx ev exp with
    | .error e => .error e
    | .ok () => checkAllDagEvents rest

def validateDagHintsWithReason (tr : DagTrace) : Except String Unit :=
  if tr.tracked.length > 64 then
    .error "dag: tracked surface count exceeds 64"
  else if tr.events.length > 256 then
    .error "dag: event count exceeds 256"
  else if tr.events.any (fun ev => ev.rtHandles.length != 4 || ev.rtOwningTex.length != 4) then
    .error "dag: event RT array length != 4"
  else
    let expected := refRunBackwardLiveness tr
    checkAllDagEvents ((tr.events.zip expected).zipIdx)

private theorem checkAllDagEvents_sound
    (items : List ((DagEventTrace × ExpectedEventHints) × Nat))
    (h : checkAllDagEvents items = .ok ()) :
    items.all (fun ((ev, exp), idx) =>
      match checkSingleDagEvent idx ev exp with
      | .ok () => true
      | .error _ => false) = true := by
  induction items with
  | nil => rfl
  | cons hd tl ih =>
    rcases hd with ⟨⟨ev, exp⟩, idx⟩
    unfold checkAllDagEvents at h
    cases hc : checkSingleDagEvent idx ev exp with
    | error e =>
      simp [hc] at h
    | ok u =>
      simp [hc] at h
      simp [hc, ih h]

/-- Conformance (`F12`): an accepted `DagTrace` matches the independent backward
    liveness reference oracle `refRunBackwardLiveness`. -/
theorem validateDagHints_conforms_to_ref (tr : DagTrace)
    (h : validateDagHintsWithReason tr = .ok ()) :
    dagEventsMatchRef tr = true := by
  unfold validateDagHintsWithReason at h
  split at h
  · contradiction
  · split at h
    · contradiction
    · split at h
      · contradiction
      · exact checkAllDagEvents_sound _ h

/-- Unconditional post-event direct read predicate (covers reads that are not
    killed by any within-event clear/overwrite). -/
def eventDirectlyReads (ev : DagEventTrace) (owningId aspectBit : Nat) : Bool :=
  match ev.kind with
  | .barrier => true
  | .pass => ev.readsAllTextures || ev.sampledTexIds.contains owningId
  | .surfaceOp =>
    owningId != 0 && ev.surfSrcOwningTex == owningId && !ev.surfSrcIsMsaaResolve &&
      (aspectBit == 1 || aspectBit == 2 || aspectBit == 4)
  | .present =>
    owningId != 0 && !ev.presentSourceIsMsaa && ev.presentSourceOwningTex == owningId &&
      aspectBit == 1
  | _ => false

private theorem find?_map_preserve_some {st : List TrackedLiveState} {f : TrackedLiveState → TrackedLiveState}
    {h : Nat} {t : TrackedLiveState}
    (hfHandle : ∀ x, (f x).handle = x.handle)
    (hFind : st.find? (fun s => s.handle == h) = some t) :
    (st.map f).find? (fun s => s.handle == h) = some (f t) := by
  induction st with
  | nil => simp at hFind
  | cons hd tl ih =>
    simp only [List.find?_cons] at hFind
    simp only [List.map_cons, List.find?_cons, hfHandle]
    cases hb : (hd.handle == h) with
    | true =>
      simp only [hb] at hFind ⊢
      injection hFind with heq
      rw [heq]
    | false =>
      simp only [hb] at hFind ⊢
      exact ih hFind

private theorem setAllLive_find? {st : List TrackedLiveState} {h : Nat} {t : TrackedLiveState}
    (hFind : st.find? (fun s => s.handle == h) = some t) :
    (setAllLive st).find? (fun s => s.handle == h) = some { t with liveMask := 0xf } :=
  find?_map_preserve_some (fun _ => rfl) hFind

private theorem setLiveByOwningId_find? {st : List TrackedLiveState} {owner mask h : Nat}
    {t : TrackedLiveState}
    (hFind : st.find? (fun s => s.handle == h) = some t) :
    ∃ t', (setLiveByOwningId st owner mask).find? (fun s => s.handle == h) = some t' ∧
          t'.owningId = t.owningId ∧
          (t'.liveMask &&& t.liveMask) = t.liveMask ∧
          (owner != 0 → t.owningId = owner → (t'.liveMask &&& mask) = mask) := by
  unfold setLiveByOwningId
  split
  · rename_i hz
    refine ⟨t, hFind, rfl, ?_, fun hne _ => ?_⟩
    · simp
    · exfalso; simp_all
  · rename_i hne
    have hRes := find?_map_preserve_some
      (f := fun s => if s.owningId == owner then { s with liveMask := s.liveMask ||| mask } else s)
      (fun x => by split <;> rfl) hFind
    refine ⟨_, hRes, ?_, ?_, ?_⟩
    · split <;> rfl
    · split
      · dsimp only
        apply Nat.eq_of_testBit_eq; intro i
        simp [Nat.testBit_and, Nat.testBit_or]
        cases t.liveMask.testBit i <;> simp
      · simp
    · intro _ hEq
      have hb : (t.owningId == owner) = true := by simp [hEq]
      simp only [hb, ↓reduceIte]
      apply Nat.eq_of_testBit_eq; intro i
      simp [Nat.testBit_and, Nat.testBit_or]
      cases mask.testBit i <;> simp

private theorem clearLiveByHandle_find?_other {st : List TrackedLiveState} {clrH mask h : Nat}
    {t : TrackedLiveState}
    (hFind : st.find? (fun s => s.handle == h) = some t) :
    ∃ t', (clearLiveByHandle st clrH mask).find? (fun s => s.handle == h) = some t' ∧
          t'.owningId = t.owningId ∧
          (t'.liveMask &&& (0xf ^^^ (mask &&& 0xf))) = (t.liveMask &&& (0xf ^^^ (mask &&& 0xf))) := by
  unfold clearLiveByHandle
  split
  · exact ⟨t, hFind, rfl, rfl⟩
  · have hRes := find?_map_preserve_some
      (f := fun s => if s.handle == clrH then { s with liveMask := s.liveMask &&& (0xf ^^^ (mask &&& 0xf)) } else s)
      (fun x => by split <;> rfl) hFind
    refine ⟨_, hRes, ?_, ?_⟩
    · split <;> rfl
    · split
      · dsimp only
        apply Nat.eq_of_testBit_eq; intro i
        simp [Nat.testBit_and]
      · rfl

private theorem foldl_setLive_preserves_bit (xs : List Nat) (st : List TrackedLiveState)
    (h owner mask bit : Nat) (t : TrackedLiveState)
    (hFind : st.find? (fun s => s.handle == h) = some t)
    (hBit : (t.liveMask &&& bit) = bit ∨ (owner != 0 ∧ owner ∈ xs ∧ (mask &&& bit) = bit ∧ t.owningId = owner)) :
    ∃ t', (xs.foldl (fun acc sid => setLiveByOwningId acc sid mask) st).find? (fun s => s.handle == h) = some t' ∧
          t'.owningId = t.owningId ∧
          (t'.liveMask &&& bit) = bit := by
  induction xs generalizing st t with
  | nil =>
    rcases hBit with hb | ⟨_, hMem, _, _⟩
    · exact ⟨t, hFind, rfl, hb⟩
    · cases hMem
  | cons hd tl ih =>
    dsimp only [List.foldl_cons]
    obtain ⟨t1, hF1, hOwn1, hKeep1, hSet1⟩ := setLiveByOwningId_find? (owner := hd) (mask := mask) hFind
    suffices hStep : (t1.liveMask &&& bit) = bit ∨
        (owner != 0 ∧ owner ∈ tl ∧ (mask &&& bit) = bit ∧ t1.owningId = owner) by
      obtain ⟨t', hF', hOwn', hB'⟩ := ih (setLiveByOwningId st hd mask) t1 hF1 hStep
      exact ⟨t', hF', hOwn'.trans hOwn1, hB'⟩
    rcases hBit with hb | ⟨hNe, hMem, hMaskBit, hOwnEq⟩
    · left
      apply Nat.eq_of_testBit_eq; intro i
      have h1 := congrArg (fun x => x.testBit i) hKeep1
      have h2 := congrArg (fun x => x.testBit i) hb
      simp only [Nat.testBit_and] at h1 h2 ⊢
      cases ht : t.liveMask.testBit i <;> cases hb' : bit.testBit i <;> simp_all
    · rcases List.mem_cons.mp hMem with rfl | hTl
      · left
        have hM := hSet1 hNe hOwnEq
        apply Nat.eq_of_testBit_eq; intro i
        have h1 := congrArg (fun x => x.testBit i) hM
        have h2 := congrArg (fun x => x.testBit i) hMaskBit
        simp only [Nat.testBit_and] at h1 h2 ⊢
        cases ht' : t1.liveMask.testBit i <;> cases hm' : mask.testBit i <;> cases hb' : bit.testBit i <;> simp_all
      · right
        exact ⟨hNe, hTl, hMaskBit, hOwn1.trans hOwnEq⟩

private theorem getLiveByHandle_of_find?_bit {st : List TrackedLiveState} {h bit : Nat}
    {t : TrackedLiveState}
    (hH : h != 0)
    (hFind : st.find? (fun s => s.handle == h) = some t)
    (hBit : (t.liveMask &&& bit) = bit) :
    (getLiveByHandle st h &&& bit) = bit := by
  unfold getLiveByHandle
  have hFalse : (h == 0) = false := by
    cases hb : (h == 0) <;> simp_all
  simp [hFalse, hFind, hBit]

private theorem setLive_preserves_bit_gen {st : List TrackedLiveState} {owner mask h bit : Nat}
    {t : TrackedLiveState}
    (hFind : st.find? (fun s => s.handle == h) = some t)
    (hBit : (t.liveMask &&& bit) = bit) :
    ∃ t', (setLiveByOwningId st owner mask).find? (fun s => s.handle == h) = some t' ∧
          t'.owningId = t.owningId ∧ (t'.liveMask &&& bit) = bit := by
  obtain ⟨t', hF, hO, hK, _⟩ := setLiveByOwningId_find? (owner := owner) (mask := mask) hFind
  refine ⟨t', hF, hO, ?_⟩
  apply Nat.eq_of_testBit_eq; intro i
  have h1 := congrArg (fun x => x.testBit i) hK
  have h2 := congrArg (fun x => x.testBit i) hBit
  simp only [Nat.testBit_and] at h1 h2 ⊢
  by_cases hbi : bit.testBit i = true
  · have hti : t.liveMask.testBit i = true := by simpa [hbi] using h2
    have ht'i : t'.liveMask.testBit i = true := by simpa [hti] using h1
    simp [hbi, ht'i]
  · simp [hbi]

private theorem clearLive_preserves_bit_gen {st : List TrackedLiveState} {clrH mask h bit : Nat}
    {t : TrackedLiveState}
    (hFind : st.find? (fun s => s.handle == h) = some t)
    (hDisj : (bit &&& (mask &&& 0xf)) = 0)
    (hBitSub : bit ≤ 0xf)
    (hBit : (t.liveMask &&& bit) = bit) :
    ∃ t', (clearLiveByHandle st clrH mask).find? (fun s => s.handle == h) = some t' ∧
          t'.owningId = t.owningId ∧ (t'.liveMask &&& bit) = bit := by
  obtain ⟨t', hF, hO, hK⟩ := clearLiveByHandle_find?_other (clrH := clrH) (mask := mask) hFind
  refine ⟨t', hF, hO, ?_⟩
  have hBitInInv : (bit &&& (0xf ^^^ (mask &&& 0xf))) = bit := by
    apply Nat.eq_of_testBit_eq; intro i
    have hd := congrArg (fun x => x.testBit i) hDisj
    simp only [Nat.testBit_and, Nat.testBit_xor, Nat.zero_testBit] at hd ⊢
    cases hbi : bit.testBit i with
    | false => simp
    | true =>
      have h0f : (0xf : Nat).testBit i = true := by
        have hi : i < 4 := by
          match Nat.lt_or_ge i 4 with
          | .inl hlt => exact hlt
          | .inr hge =>
            have hlt : bit < 2 ^ i := by
              have : 2 ^ 4 ≤ 2 ^ i := Nat.pow_le_pow_right (by omega) hge
              omega
            have hFalse := Nat.testBit_lt_two_pow hlt
            rw [hbi] at hFalse; cases hFalse
        rcases i with _ | _ | _ | _ | n <;> (first | decide | omega)
      simp [hbi, h0f] at hd ⊢
      exact hd
  apply Nat.eq_of_testBit_eq; intro i
  have h1 := congrArg (fun x => x.testBit i) hK
  have h2 := congrArg (fun x => x.testBit i) hBit
  have h3 := congrArg (fun x => x.testBit i) hBitInInv
  simp only [Nat.testBit_and] at h1 h2 h3 ⊢
  cases hb : bit.testBit i with
  | false => simp
  | true =>
    have hti : t.liveMask.testBit i = true := by simpa [hb] using h2
    have hmi : (0xf ^^^ (mask &&& 0xf)).testBit i = true := by simpa [hb] using h3
    have ht'i : t'.liveMask.testBit i = true := by simpa [hti, hmi] using h1
    simp [ht'i]

private def trackHo (x : TrackedLiveState) : Nat × Nat := (x.handle, x.owningId)

private theorem map_ho_map (st : List TrackedLiveState) (f : TrackedLiveState → TrackedLiveState)
    (hf : ∀ x, trackHo (f x) = trackHo x) :
    (st.map f).map trackHo = st.map trackHo := by
  induction st with
  | nil => rfl
  | cons hd tl ih => simp only [List.map_cons, hf, ih]

private theorem map_ho_setAllLive (st : List TrackedLiveState) :
    (setAllLive st).map trackHo = st.map trackHo :=
  map_ho_map st _ (fun _ => rfl)

private theorem map_ho_setLiveByOwningId (st : List TrackedLiveState) (owner mask : Nat) :
    (setLiveByOwningId st owner mask).map trackHo = st.map trackHo := by
  unfold setLiveByOwningId
  cases (owner == 0) with
  | true => rfl
  | false =>
    apply map_ho_map
    intro x
    cases (x.owningId == owner) <;> rfl

private theorem map_ho_clearLiveByHandle (st : List TrackedLiveState) (clrH mask : Nat) :
    (clearLiveByHandle st clrH mask).map trackHo = st.map trackHo := by
  unfold clearLiveByHandle
  cases (clrH == 0) with
  | true => rfl
  | false =>
    apply map_ho_map
    intro x
    cases (x.handle == clrH) <;> rfl

private theorem map_ho_ite {c : Bool} {a b : List TrackedLiveState} {ref : List (Nat × Nat)}
    (ha : a.map trackHo = ref) (hb : b.map trackHo = ref) :
    (if c then a else b).map trackHo = ref := by
  cases c <;> simp [ha, hb]

private theorem map_ho_foldl {α : Type} (xs : List α) (f : List TrackedLiveState → α → List TrackedLiveState)
    (hf : ∀ a x, (f a x).map trackHo = a.map trackHo) (st : List TrackedLiveState) :
    (xs.foldl f st).map trackHo = st.map trackHo := by
  induction xs generalizing st with
  | nil => rfl
  | cons hd tl ih =>
    dsimp only [List.foldl_cons]
    exact (ih (f st hd)).trans (hf st hd)

private theorem find?_of_map_ho_eq {a b : List TrackedLiveState} {h : Nat} {t : TrackedLiveState}
    (heq : a.map trackHo = b.map trackHo)
    (hFind : a.find? (fun x => x.handle == h) = some t) :
    ∃ t', b.find? (fun x => x.handle == h) = some t' ∧ t'.owningId = t.owningId := by
  induction a generalizing b with
  | nil => simp at hFind
  | cons ha ta ih =>
    cases b with
    | nil => simp at heq
    | cons hb tb =>
      simp only [List.map_cons, List.cons.injEq] at heq
      obtain ⟨hHead, hTail⟩ := heq
      have hH : hb.handle = ha.handle := congrArg Prod.fst hHead.symm
      have hO : hb.owningId = ha.owningId := congrArg Prod.snd hHead.symm
      simp only [List.find?_cons] at hFind ⊢
      cases hEq : (ha.handle == h) with
      | true =>
        simp only [hH, hEq] at hFind ⊢
        injection hFind with ht; rw [← ht]
        exact ⟨hb, rfl, hO⟩
      | false =>
        simp only [hH, hEq] at hFind ⊢
        exact ih hTail hFind

private theorem map_ho_passCont (st : List TrackedLiveState) (ev : DagEventTrace) :
    (if ev.continuesInLookahead || ev.continuesAfterQuery then
       let s1 := (ev.rtOwningTex.take 4).foldl (fun acc owner =>
         if owner != 0 then setLiveByOwningId acc owner 1 else acc) st
       if ev.dsOwningTex != 0 then setLiveByOwningId s1 ev.dsOwningTex 6 else s1
     else st).map trackHo = st.map trackHo := by
  apply map_ho_ite _ rfl
  have hs1 : ((ev.rtOwningTex.take 4).foldl (fun acc owner =>
      if owner != 0 then setLiveByOwningId acc owner 1 else acc) st).map trackHo = st.map trackHo :=
    map_ho_foldl _ _ (fun a o => map_ho_ite (map_ho_setLiveByOwningId a o 1) rfl) st
  exact map_ho_ite ((map_ho_setLiveByOwningId _ _ 6).trans hs1) hs1

private theorem map_ho_stepBackwardPassPreSample (stCont : List TrackedLiveState)
    (ev : DagEventTrace) (stripped : Nat) :
    (stepBackwardPassPreSample stCont ev stripped).map trackHo = stCont.map trackHo := by
  unfold stepBackwardPassPreSample
  dsimp only
  have hs1 : ((List.range 4).foldl (fun acc s =>
      let rtH := getNatAt ev.rtHandles s 0
      if rtH == 0 then acc
      else if (ev.pendingClearAspects &&& 1) != 0 || hasBit ev.fullOverwriteColorMask s then
        clearLiveByHandle acc rtH 9
      else if !hasBit stripped s || ev.openAtChunkEnd then
        setLiveByOwningId acc (getNatAt ev.rtOwningTex s 0) 1
      else acc) stCont).map trackHo = stCont.map trackHo :=
    map_ho_foldl _ _ (fun a s =>
      map_ho_ite rfl
        (map_ho_ite (map_ho_clearLiveByHandle a _ 9)
          (map_ho_ite (map_ho_setLiveByOwningId a _ 1) rfl))) stCont
  apply map_ho_ite hs1
  apply map_ho_ite
  · exact (map_ho_clearLiveByHandle _ ev.dsHandle 4).trans (map_ho_ite
      ((map_ho_clearLiveByHandle _ ev.dsHandle 2).trans hs1)
      (map_ho_ite ((map_ho_setLiveByOwningId _ ev.dsOwningTex 2).trans hs1) hs1))
  · apply map_ho_ite
    · exact (map_ho_setLiveByOwningId _ ev.dsOwningTex 4).trans (map_ho_ite
        ((map_ho_clearLiveByHandle _ ev.dsHandle 2).trans hs1)
        (map_ho_ite ((map_ho_setLiveByOwningId _ ev.dsOwningTex 2).trans hs1) hs1))
    · exact map_ho_ite
        ((map_ho_clearLiveByHandle _ ev.dsHandle 2).trans hs1)
        (map_ho_ite ((map_ho_setLiveByOwningId _ ev.dsOwningTex 2).trans hs1) hs1)

private theorem map_ho_stepBackwardEvent (st : List TrackedLiveState) (ev : DagEventTrace) :
    (stepBackwardEvent st ev).1.map trackHo = st.map trackHo := by
  unfold stepBackwardEvent
  cases ev.kind <;> dsimp only
  · -- pass
    apply map_ho_ite
    · exact (map_ho_setAllLive _).trans ((map_ho_stepBackwardPassPreSample _ ev _).trans (map_ho_passCont st ev))
    · exact (map_ho_foldl _ _ (fun a sid => map_ho_setLiveByOwningId a sid 0x7) _).trans
        ((map_ho_stepBackwardPassPreSample _ ev _).trans (map_ho_passCont st ev))
  · -- clear
    have hs1 : ((List.range 4).foldl (fun acc s =>
        let rtH := getNatAt ev.rtHandles s 0
        if rtH == 0 then acc
        else if (ev.clearPartialReadMask &&& 1) != 0 then setLiveByOwningId acc (getNatAt ev.rtOwningTex s 0) 1
        else if (ev.clearFullCoverageMask &&& 1) != 0 then clearLiveByHandle acc rtH 9
        else acc) st).map trackHo = st.map trackHo :=
      map_ho_foldl _ _ (fun a s =>
        map_ho_ite rfl
          (map_ho_ite (map_ho_setLiveByOwningId a _ 1)
            (map_ho_ite (map_ho_clearLiveByHandle a _ 9) rfl))) st
    have hDsD : ∀ (c1 c2 : Bool) (m1 m2 : Nat) (x : List TrackedLiveState),
        x.map trackHo = st.map trackHo →
        (if c1 then setLiveByOwningId x ev.dsOwningTex m1
         else if c2 then clearLiveByHandle x ev.dsHandle m2
         else x).map trackHo = st.map trackHo := fun _ _ m1 m2 x hx =>
      map_ho_ite ((map_ho_setLiveByOwningId x _ m1).trans hx)
        (map_ho_ite ((map_ho_clearLiveByHandle x _ m2).trans hx) hx)
    apply map_ho_ite hs1
    exact hDsD _ _ 4 4 _ (hDsD _ _ 2 2 _ hs1)
  · -- barrier
    exact map_ho_setAllLive st
  · -- present
    apply (map_ho_map _ _ (fun x => by cases (x.crossFrameDiscardMask == 0) <;> rfl)).trans
    apply map_ho_ite
    · apply (map_ho_setLiveByOwningId _ ev.presentSourceOwningTex 0x8).trans
      apply map_ho_ite
      · exact (map_ho_clearLiveByHandle _ ev.autoDsHandle 6).trans
          (map_ho_ite (map_ho_setLiveByOwningId st ev.presentSourceOwningTex 1)
            (map_ho_ite (map_ho_clearLiveByHandle st ev.presentSourceHandle 1) rfl))
      · exact map_ho_ite (map_ho_setLiveByOwningId st ev.presentSourceOwningTex 1)
          (map_ho_ite (map_ho_clearLiveByHandle st ev.presentSourceHandle 1) rfl)
    · apply map_ho_ite
      · exact (map_ho_clearLiveByHandle _ ev.autoDsHandle 6).trans
          (map_ho_ite (map_ho_setLiveByOwningId st ev.presentSourceOwningTex 1)
            (map_ho_ite (map_ho_clearLiveByHandle st ev.presentSourceHandle 1) rfl))
      · exact map_ho_ite (map_ho_setLiveByOwningId st ev.presentSourceOwningTex 1)
          (map_ho_ite (map_ho_clearLiveByHandle st ev.presentSourceHandle 1) rfl)
  · -- surfaceOp
    apply map_ho_ite
    · exact (map_ho_setLiveByOwningId _ ev.surfSrcOwningTex _).trans
        (map_ho_ite (map_ho_clearLiveByHandle st ev.surfDstHandle 9)
          (map_ho_ite (map_ho_setLiveByOwningId st ev.surfDstOwningTex 0x7) rfl))
    · exact map_ho_ite (map_ho_clearLiveByHandle st ev.surfDstHandle 9)
        (map_ho_ite (map_ho_setLiveByOwningId st ev.surfDstOwningTex 0x7) rfl)
  · -- pendingClearFlush
    have hs1 : (if (ev.pendingClearAspects &&& 1) != 0 then
        (List.range 4).foldl (fun a s =>
          let rtH := getNatAt ev.rtHandles s 0
          if rtH != 0 then clearLiveByHandle a rtH 9 else a) st
      else st).map trackHo = st.map trackHo :=
      map_ho_ite
        (map_ho_foldl (List.range 4) _ (fun a s =>
          map_ho_ite (map_ho_clearLiveByHandle a _ 9) rfl) st)
        rfl
    apply map_ho_ite
    · exact map_ho_ite
        ((map_ho_clearLiveByHandle _ ev.dsHandle 4).trans
          (map_ho_ite ((map_ho_clearLiveByHandle _ ev.dsHandle 2).trans hs1) hs1))
        (map_ho_ite ((map_ho_clearLiveByHandle _ ev.dsHandle 2).trans hs1) hs1)
    · exact hs1

/-- Liveness-preservation step (`F12`): if `ev` unconditionally reads
    `(t.owningId, aspectBit)` for `aspectBit ∈ {1, 2, 4}`, then
    `stepBackwardEvent` preserves the tracked entry and sets `aspectBit` live. -/
theorem stepBackwardEvent_marks_direct_reader_live
    (st : List TrackedLiveState) (ev : DagEventTrace)
    (h aspectBit : Nat) (t : TrackedLiveState)
    (hFind : st.find? (fun s => s.handle == h) = some t)
    (hOwnNe : t.owningId ≠ 0)
    (hAsp : aspectBit = 1 ∨ aspectBit = 2 ∨ aspectBit = 4)
    (hRead : eventDirectlyReads ev t.owningId aspectBit = true) :
    ∃ t', (stepBackwardEvent st ev).1.find? (fun s => s.handle == h) = some t' ∧
          t'.owningId = t.owningId ∧
          (t'.liveMask &&& aspectBit) = aspectBit := by
  have hAspMask : ∀ m, m = 0xf ∨ m = 0x7 → (m &&& aspectBit) = aspectBit := by
    intro m hm
    rcases hAsp with rfl | rfl | rfl <;> rcases hm with rfl | rfl <;> decide
  unfold eventDirectlyReads at hRead
  unfold stepBackwardEvent
  cases hK : ev.kind with
  | pendingClearFlush => simp [hK] at hRead
  | clear => simp [hK] at hRead
  | barrier =>
    dsimp only
    exact ⟨{ t with liveMask := 0xf }, setAllLive_find? hFind, rfl, hAspMask 0xf (Or.inl rfl)⟩
  | present =>
    simp only [hK, Bool.and_eq_true, bne_iff_ne, ne_eq, beq_iff_eq] at hRead
    obtain ⟨⟨⟨hOwnNe, hNotMsaa⟩, hSrcEq⟩, hAspEq⟩ := hRead
    subst hAspEq
    have hNotMsaa' : (!ev.presentSourceIsMsaa) = true := by simpa using hNotMsaa
    dsimp only
    have hSt1 := setLiveByOwningId_find? (owner := ev.presentSourceOwningTex) (mask := 1) hFind
    obtain ⟨t1, hF1, hO1, _, hSet1⟩ := hSt1
    have hBit1 : (t1.liveMask &&& 1) = 1 :=
      hSet1 (by simp [hSrcEq, hOwnNe]) (hSrcEq.symm)
    have hSt2 : ∃ t2, (if ev.discardDepthStencilOnPresent && ev.autoDsHandle != 0 then
        clearLiveByHandle (if !ev.presentSourceIsMsaa then setLiveByOwningId st ev.presentSourceOwningTex 1
          else if ev.discardBackbufferOnPresent && ev.presentSourceHandle != 0 then
            clearLiveByHandle st ev.presentSourceHandle 1 else st) ev.autoDsHandle 6
        else (if !ev.presentSourceIsMsaa then setLiveByOwningId st ev.presentSourceOwningTex 1
          else if ev.discardBackbufferOnPresent && ev.presentSourceHandle != 0 then
            clearLiveByHandle st ev.presentSourceHandle 1 else st)).find? (fun s => s.handle == h) = some t2 ∧
        t2.owningId = t.owningId ∧ (t2.liveMask &&& 1) = 1 := by
      simp only [hNotMsaa', ↓reduceIte]
      split
      · obtain ⟨t2, hF2, hO2, hB2⟩ := clearLive_preserves_bit_gen (mask := 6) hF1 (by decide) (by decide) hBit1
        exact ⟨t2, hF2, hO2.trans hO1, hB2⟩
      · exact ⟨t1, hF1, hO1, hBit1⟩
    obtain ⟨t2, hF2, hO2, hBit2⟩ := hSt2
    have hMsaaF : ev.presentSourceIsMsaa = false := by
      cases hx : ev.presentSourceIsMsaa <;> simp_all
    let s2 := if ev.discardDepthStencilOnPresent && ev.autoDsHandle != 0 then
        clearLiveByHandle (if !ev.presentSourceIsMsaa then setLiveByOwningId st ev.presentSourceOwningTex 1
          else if ev.discardBackbufferOnPresent && ev.presentSourceHandle != 0 then
            clearLiveByHandle st ev.presentSourceHandle 1 else st) ev.autoDsHandle 6
        else (if !ev.presentSourceIsMsaa then setLiveByOwningId st ev.presentSourceOwningTex 1
          else if ev.discardBackbufferOnPresent && ev.presentSourceHandle != 0 then
            clearLiveByHandle st ev.presentSourceHandle 1 else st)
    have hF2b : (if ev.presentSourceIsMsaa then
        setLiveByOwningId s2 ev.presentSourceOwningTex 0x8 else s2).find? (fun s => s.handle == h) = some t2 := by
      simpa [hMsaaF, s2] using hF2
    have hMap := find?_map_preserve_some
      (f := fun s =>
        if s.crossFrameDiscardMask == 0 then s
        else
          let m0 := s.crossFrameDiscardMask &&& 0x7
          let m1 :=
            if !ev.presentSourceIsMsaa && ev.presentSourceOwningTex != 0 &&
                s.owningId == ev.presentSourceOwningTex then
              m0 &&& 6
            else m0
          { s with liveMask := s.liveMask &&& (0xf ^^^ m1) })
      (fun x => by split <;> rfl) hF2b
    refine ⟨_, hMap, ?_, ?_⟩
    · split <;> exact hO2
    · split
      · exact hBit2
      · dsimp only
        have hCond : (!ev.presentSourceIsMsaa && ev.presentSourceOwningTex != 0 &&
            t2.owningId == ev.presentSourceOwningTex) = true := by
          simp [hNotMsaa', hO2, hSrcEq, hOwnNe]
        simp only [hCond, ↓reduceIte]
        have hBit1In : (1 &&& (0xf ^^^ ((t2.crossFrameDiscardMask &&& 0x7) &&& 6))) = 1 := by
          apply Nat.eq_of_testBit_eq; intro i
          cases i with
          | zero =>
            rw [Nat.testBit_and, Nat.testBit_xor, Nat.testBit_and]
            simp
          | succ n =>
            have hOne : (1 : Nat).testBit (n + 1) = false :=
              Nat.testBit_lt_two_pow (Nat.one_lt_pow (Nat.succ_ne_zero n) (by omega))
            rw [Nat.testBit_and, hOne]; simp
        apply Nat.eq_of_testBit_eq; intro i
        have h1 := congrArg (fun x => x.testBit i) hBit2
        have h2 := congrArg (fun x => x.testBit i) hBit1In
        rw [Nat.testBit_and] at h1 h2 ⊢
        rw [Nat.testBit_and]
        cases i with
        | zero =>
          have hOne0 : (1 : Nat).testBit 0 = true := by decide
          rw [hOne0] at h1 h2 ⊢
          rw [Bool.and_true] at h1 ⊢
          rw [Bool.true_and] at h2
          rw [h1, h2]; rfl
        | succ n =>
          have hOne : (1 : Nat).testBit (n + 1) = false :=
            Nat.testBit_lt_two_pow (Nat.one_lt_pow (Nat.succ_ne_zero n) (by omega))
          rw [hOne]; simp
  | surfaceOp =>
    simp only [hK, Bool.and_eq_true, bne_iff_ne, ne_eq, beq_iff_eq] at hRead
    obtain ⟨⟨⟨hOwnNe, hSrcEq⟩, hNotMsaa⟩, hAspOk⟩ := hRead
    dsimp only
    have hSurvives : ∀ (s0 : List TrackedLiveState),
        (∃ ts, s0.find? (fun s => s.handle == h) = some ts ∧ ts.owningId = t.owningId) →
        ∃ t', (if ev.surfSrcOwningTex != 0 then
          setLiveByOwningId s0 ev.surfSrcOwningTex (if ev.surfSrcIsMsaaResolve then 0x8 else 0x7)
          else s0).find? (fun s => s.handle == h) = some t' ∧
          t'.owningId = t.owningId ∧ (t'.liveMask &&& aspectBit) = aspectBit := by
      rintro s0 ⟨ts, hFs, hOs⟩
      have hSrcNe : (ev.surfSrcOwningTex != 0) = true := by simp [hSrcEq, hOwnNe]
      have hMsaaF : ev.surfSrcIsMsaaResolve = false := by
        cases hx : ev.surfSrcIsMsaaResolve <;> simp_all
      simp only [hSrcNe, hMsaaF, ↓reduceIte]
      obtain ⟨t', hF', hO', _, hS'⟩ :=
        setLiveByOwningId_find? (owner := ev.surfSrcOwningTex) (mask := 0x7) hFs
      have hMask := hS' (by simp [hSrcEq, hOwnNe]) (hOs.trans hSrcEq.symm)
      refine ⟨t', hF', hO'.trans hOs, ?_⟩
      have hAM := hAspMask 0x7 (Or.inr rfl)
      apply Nat.eq_of_testBit_eq; intro i
      have h1 := congrArg (fun x => x.testBit i) hMask
      have h2 := congrArg (fun x => x.testBit i) hAM
      simp only [Nat.testBit_and] at h1 h2 ⊢
      by_cases hbi : aspectBit.testBit i = true
      · have h7i : (0x7 : Nat).testBit i = true := by simpa [hbi] using h2
        have ht'i : t'.liveMask.testBit i = true := by simpa [h7i] using h1
        simp [hbi, ht'i]
      · simp [hbi]
    apply hSurvives
    split
    · obtain ⟨t1, hF1, hO1, _⟩ := clearLiveByHandle_find?_other (clrH := ev.surfDstHandle) (mask := 9) hFind
      exact ⟨t1, hF1, hO1⟩
    · split
      · obtain ⟨t1, hF1, hO1, _, _⟩ := setLiveByOwningId_find? (owner := ev.surfDstOwningTex) (mask := 0x7) hFind
        exact ⟨t1, hF1, hO1⟩
      · exact ⟨t, hFind, rfl⟩
  | pass =>
    simp only [hK, Bool.or_eq_true] at hRead
    dsimp only
    let stCont :=
      if ev.continuesInLookahead || ev.continuesAfterQuery then
        let s1 := (ev.rtOwningTex.take 4).foldl (fun acc owner =>
          if owner != 0 then setLiveByOwningId acc owner 1 else acc) st
        if ev.dsOwningTex != 0 then setLiveByOwningId s1 ev.dsOwningTex 6 else s1
      else st
    let presentColorMask := computePresentColorMask ev
    let dsAttached :=
      ev.dsHandle != 0 && (ev.usesDepth || ev.usesStencil || (ev.pendingClearAspects &&& 6) != 0)
    let clearedColorMask := if (ev.pendingClearAspects &&& 1) != 0 then presentColorMask else 0
    let stripped := refComputePassColorStripMask true true presentColorMask ev.colorWrittenMask clearedColorMask dsAttached
    have hHoSt2 : (stepBackwardPassPreSample stCont ev stripped).map trackHo = st.map trackHo :=
      (map_ho_stepBackwardPassPreSample stCont ev stripped).trans (map_ho_passCont st ev)
    obtain ⟨t2, hF2, hO2⟩ := find?_of_map_ho_eq hHoSt2.symm hFind
    cases hAll' : ev.readsAllTextures with
    | true =>
      exact ⟨{ t2 with liveMask := 0xf }, setAllLive_find? hF2, hO2, hAspMask 0xf (Or.inl rfl)⟩
    | false =>
      have hSamp : ev.sampledTexIds.contains t.owningId = true := by
        simpa [hAll'] using hRead
      have hMem : t2.owningId ∈ ev.sampledTexIds := by
        rw [hO2]; exact List.contains_iff_mem.mp hSamp
      have hNe : (t2.owningId != 0) = true := by
        rw [hO2]; simp [hOwnNe]
      obtain ⟨t', hF', hO', hB'⟩ := foldl_setLive_preserves_bit ev.sampledTexIds _ h t2.owningId 0x7 aspectBit t2 hF2
        (Or.inr ⟨hNe, hMem, hAspMask 0x7 (Or.inr rfl), rfl⟩)
      exact ⟨t', hF', hO'.trans hO2, hB'⟩

private theorem testBit_one_shiftLeft (n k : Nat) :
    (1 <<< n).testBit k = (k == n) := by
  rw [Nat.testBit_shiftLeft]
  cases Nat.lt_or_ge k n with
  | inl hlt =>
    have h1 : decide (n ≤ k) = false := by simp; omega
    have h2 : (k == n) = false := by simp; omega
    rw [h1, h2]; rfl
  | inr hge =>
    have h1 : decide (n ≤ k) = true := by simp [hge]
    rw [h1, Bool.true_and]
    cases hd : k - n with
    | zero =>
      have heq : k = n := by omega
      simp [heq]
    | succ m =>
      have hne : k ≠ n := by omega
      have hOne : (1 : Nat).testBit (m + 1) = false :=
        Nat.testBit_lt_two_pow (Nat.one_lt_pow (Nat.succ_ne_zero m) (by omega))
      simp [hOne, hne]

private theorem hasBit_or_shiftLeft_ne {acc hd s : Nat}
    (ha : hasBit acc s = false) (hne : hd ≠ s) :
    hasBit (acc ||| (1 <<< hd)) s = false := by
  unfold hasBit at ha ⊢
  simp only [bne_eq_false_iff_eq] at ha ⊢
  apply Nat.eq_of_testBit_eq; intro k
  rw [Nat.testBit_and, Nat.testBit_or, testBit_one_shiftLeft hd k, testBit_one_shiftLeft s k, Nat.zero_testBit]
  cases hk : (k == s) with
  | false => simp
  | true =>
    have hEq : k = s := eq_of_beq hk
    subst k
    have hHdF : (s == hd) = false := by simp [hne.symm]
    have hAcc := congrArg (fun x => x.testBit s) ha
    rw [Nat.testBit_and, testBit_one_shiftLeft s s, Nat.zero_testBit] at hAcc
    simp at hAcc
    simp [hHdF, hAcc]

private theorem passColorDiscardMask_no_bit (st : List TrackedLiveState) (ev : DagEventTrace) (s : Nat)
    (hPass : ev.kind = .pass)
    (hNoCont : ev.continuesInLookahead = false ∧ ev.continuesAfterQuery = false)
    (hLive : (getLiveByHandle st (getNatAt ev.rtHandles s 0) &&& 1) = 1) :
    hasBit (stepBackwardEvent st ev).2.colorDiscardMask s = false := by
  unfold stepBackwardEvent
  rw [hPass]
  dsimp only
  rw [hNoCont.1, hNoCont.2]
  simp only [Bool.or_self, Bool.false_eq_true, ↓reduceIte]
  cases hSplit : ev.splitByPerN with
  | true => simp [hasBit]
  | false =>
    have hFold : ∀ (stripped : Nat) (xs : List Nat) (acc : Nat),
        hasBit acc s = false →
        hasBit (xs.foldl (fun a sl =>
          let rtH := getNatAt ev.rtHandles sl 0
          let rtId := getNatAt ev.rtOwningTex sl 0
          if rtH == 0 || hasBit stripped sl || refIsAliasedAttachment ev rtId then a
          else if (getLiveByHandle st rtH &&& 1) == 0 then a ||| (1 <<< sl)
          else a) acc) s = false := by
      intro stripped xs
      induction xs with
      | nil => intro acc ha; exact ha
      | cons hd tl ih =>
        intro acc ha; dsimp only [List.foldl_cons]
        apply ih
        by_cases hSkip : (getNatAt ev.rtHandles hd 0 == 0 || hasBit stripped hd ||
            refIsAliasedAttachment ev (getNatAt ev.rtOwningTex hd 0)) = true
        · simpa [hSkip] using ha
        · have hSkipF : (getNatAt ev.rtHandles hd 0 == 0 || hasBit stripped hd ||
              refIsAliasedAttachment ev (getNatAt ev.rtOwningTex hd 0)) = false := by
            cases hx : (getNatAt ev.rtHandles hd 0 == 0 || hasBit stripped hd ||
              refIsAliasedAttachment ev (getNatAt ev.rtOwningTex hd 0)) <;> simp_all
          simp only [hSkipF, Bool.false_eq_true, ↓reduceIte]
          by_cases hDead : ((getLiveByHandle st (getNatAt ev.rtHandles hd 0) &&& 1) == 0) = true
          · simp only [hDead, ↓reduceIte]
            have hne : hd ≠ s := by
              intro heq; subst heq
              rw [hLive] at hDead; cases hDead
            exact hasBit_or_shiftLeft_ne ha hne
          · have hDeadF : ((getLiveByHandle st (getNatAt ev.rtHandles hd 0) &&& 1) == 0) = false := by
              cases hx : ((getLiveByHandle st (getNatAt ev.rtHandles hd 0) &&& 1) == 0) <;> simp_all
            simp only [hDeadF, Bool.false_eq_true, ↓reduceIte]
            exact ha
    exact hFold _ (List.range 4) 0 (by simp [hasBit])

/-- Liveness-preservation corollary (`F12`): in any validated `DagTrace`, if a
    pass event `ev1` at index `i` is immediately followed by `ev2` at `i + 1`
    and `ev1` discards color slot `s` whose tracked surface has `owningId ≠ 0`
    (with no lookahead/query continuation), then `ev2` cannot directly read
    `(owningId, color)`. -/
theorem validateDagHints_no_discard_before_immediate_read
    (tr : DagTrace) (i s : Nat) (ev1 ev2 : DagEventTrace) (ts : TrackedSurfaceTrace)
    (hVal : validateDagHintsWithReason tr = .ok ())
    (hEv1 : tr.events[i]? = some ev1)
    (hEv2 : tr.events[i + 1]? = some ev2)
    (hPass : ev1.kind = .pass)
    (hNoCont : ev1.continuesInLookahead = false ∧ ev1.continuesAfterQuery = false)
    (hTrack : tr.tracked.find? (fun x => x.handle == getNatAt ev1.rtHandles s 0) = some ts)
    (_hOwnMatch : ts.owningId = getNatAt ev1.rtOwningTex s 0)
    (hOwnNe : ts.owningId ≠ 0)
    (hHNe : getNatAt ev1.rtHandles s 0 ≠ 0)
    (hDisc : hasBit ev1.claimedColorDiscardMask s = true) :
    eventDirectlyReads ev2 ts.owningId 1 = false := by
  cases hRead : eventDirectlyReads ev2 ts.owningId 1
  · rfl
  exfalso
  have hMatch := validateDagHints_conforms_to_ref tr hVal
  -- Unfold conformance at index `i` to expose the exact backward state after `ev2`.
  have hAll := List.all_eq_true.mp (by unfold dagEventsMatchRef at hMatch; exact hMatch)
  have hLen1 : i + 1 < tr.events.length := by
    match Nat.lt_or_ge (i + 1) tr.events.length with
    | .inl hlt => exact hlt
    | .inr hge => rw [List.getElem?_eq_none hge] at hEv2; cases hEv2
  have hRefEq : (refRunBackwardLiveness tr).length = tr.events.length := by
    unfold refRunBackwardLiveness
    have : ∀ (es : List DagEventTrace) (st : List TrackedLiveState) (acc : List ExpectedEventHints),
        (es.foldl (fun (p : List TrackedLiveState × List ExpectedEventHints) e =>
          let (s', x) := stepBackwardEvent p.1 e; (s', x :: p.2)) (st, acc)).2.length =
          acc.length + es.length := by
      intro es
      induction es with
      | nil => intro st acc; simp
      | cons hd tl ih =>
        intro st acc; dsimp only [List.foldl_cons]
        have := ih (stepBackwardEvent st hd).1 ((stepBackwardEvent st hd).2 :: acc)
        simp only [List.length_cons] at this ⊢; omega
    simpa [List.length_reverse] using this tr.events.reverse _ []
  -- Direct extraction of `st` entering `ev1` = output of `stepBackwardEvent _ ev2`.
  have hFoldStep : ∀ (pre suf : List DagEventTrace) (st0 : List TrackedLiveState) (acc0 : List ExpectedEventHints),
      ((pre ++ ev1 :: ev2 :: suf).reverse.foldl
        (fun (p : List TrackedLiveState × List ExpectedEventHints) e =>
          let (s', x) := stepBackwardEvent p.1 e; (s', x :: p.2)) (st0, acc0)).2[pre.length]? =
      some (stepBackwardEvent (stepBackwardEvent
        (suf.reverse.foldl (fun (p : List TrackedLiveState × List ExpectedEventHints) e =>
          let (s', x) := stepBackwardEvent p.1 e; (s', x :: p.2)) (st0, acc0)).1 ev2).1 ev1).2 := by
    intro pre suf st0 acc0
    have hRev : (pre ++ ev1 :: ev2 :: suf).reverse = suf.reverse ++ ev2 :: ev1 :: pre.reverse := by
      simp [List.reverse_append, List.append_assoc]
    rw [hRev, List.foldl_append]
    let pMid := suf.reverse.foldl
      (fun (p : List TrackedLiveState × List ExpectedEventHints) e =>
        let (s', x) := stepBackwardEvent p.1 e; (s', x :: p.2)) (st0, acc0)
    dsimp only [List.foldl_cons]
    have hPushLen : ∀ (es : List DagEventTrace) (stA : List TrackedLiveState)
        (x : ExpectedEventHints) (accA : List ExpectedEventHints),
        (es.foldl (fun (p : List TrackedLiveState × List ExpectedEventHints) e =>
          let (s', y) := stepBackwardEvent p.1 e; (s', y :: p.2)) (stA, x :: accA)).2[es.length]? =
        some x := by
      intro es
      induction es with
      | nil => intro stA x accA; rfl
      | cons hd tl ih =>
        intro stA x accA; dsimp only [List.foldl_cons, List.length_cons]
        have hAdv : ∀ (ys : List DagEventTrace) (stB : List TrackedLiveState)
            (xs : List ExpectedEventHints) (k : Nat),
            (ys.foldl (fun (p : List TrackedLiveState × List ExpectedEventHints) e =>
              let (s', y) := stepBackwardEvent p.1 e; (s', y :: p.2)) (stB, xs)).2[ys.length + k]? =
            xs[k]? := by
          intro ys
          induction ys with
          | nil => intro stB xs k; simp
          | cons y yt ihy =>
            intro stB xs k; dsimp only [List.foldl_cons, List.length_cons]
            rw [show yt.length + 1 + k = yt.length + (k + 1) by omega]
            simpa using ihy (stepBackwardEvent stB y).1 ((stepBackwardEvent stB y).2 :: xs) (k + 1)
        exact hAdv tl (stepBackwardEvent stA hd).1
          ((stepBackwardEvent stA hd).2 :: x :: accA) 1
    have hRes := hPushLen pre.reverse
      (stepBackwardEvent (stepBackwardEvent pMid.1 ev2).1 ev1).1
      (stepBackwardEvent (stepBackwardEvent pMid.1 ev2).1 ev1).2
      ((stepBackwardEvent pMid.1 ev2).2 :: pMid.2)
    rw [List.length_reverse] at hRes
    exact hRes
  have hSplit : ∀ (es : List DagEventTrace) (k : Nat),
      es[k]? = some ev1 → es[k + 1]? = some ev2 →
      ∃ pre suf, es = pre ++ ev1 :: ev2 :: suf ∧ pre.length = k := by
    intro es
    induction es with
    | nil => intro k h1; simp at h1
    | cons hd tl ih =>
      intro k h1 h2
      cases k with
      | zero =>
        simp only [List.getElem?_cons_zero, Option.some.injEq] at h1
        simp only [List.getElem?_cons_succ] at h2
        cases tl with
        | nil => simp at h2
        | cons hd2 tl2 =>
          simp only [List.getElem?_cons_zero, Option.some.injEq] at h2
          exact ⟨[], tl2, by rw [h1, h2]; rfl, rfl⟩
      | succ k' =>
        simp only [List.getElem?_cons_succ] at h1 h2
        obtain ⟨pre, suf, heq, hlen⟩ := ih k' h1 h2
        exact ⟨hd :: pre, suf, by simp [heq], by simp [hlen]⟩
  obtain ⟨pre, suf, hEvEq, hPreLen⟩ := hSplit tr.events i hEv1 hEv2
  have hStTrack : ∀ (es : List DagEventTrace) (st : List TrackedLiveState),
      (∃ t0, st.find? (fun x => x.handle == getNatAt ev1.rtHandles s 0) = some t0 ∧ t0.owningId = ts.owningId) →
      ∃ t1, (es.foldl (fun (p : List TrackedLiveState × List ExpectedEventHints) e =>
        let (s', x) := stepBackwardEvent p.1 e; (s', x :: p.2)) (st, [])).1.find?
        (fun x => x.handle == getNatAt ev1.rtHandles s 0) = some t1 ∧ t1.owningId = ts.owningId := by
    have hFoldHo : ∀ (es : List DagEventTrace) (acc : List TrackedLiveState × List ExpectedEventHints),
        (es.foldl (fun (p : List TrackedLiveState × List ExpectedEventHints) e =>
          let (s', x) := stepBackwardEvent p.1 e; (s', x :: p.2)) acc).1.map trackHo =
        acc.1.map trackHo := by
      intro es
      induction es with
      | nil => intro acc; rfl
      | cons hd tl ih =>
        intro acc; dsimp only [List.foldl_cons]
        exact (ih ((stepBackwardEvent acc.1 hd).1, (stepBackwardEvent acc.1 hd).2 :: acc.2)).trans
          (map_ho_stepBackwardEvent acc.1 hd)
    rintro es st ⟨t0, ht0, ho0⟩
    obtain ⟨t1, ht1, ho1⟩ := find?_of_map_ho_eq (hFoldHo es (st, [])).symm ht0
    exact ⟨t1, ht1, ho1.trans ho0⟩
  -- Apply hFoldStep to obtain the exact expected hint at index `i`
  have hRevSplit : (pre ++ ev1 :: ev2 :: suf).reverse = suf.reverse ++ ev2 :: ev1 :: pre.reverse := by
    simp [List.reverse_append, List.append_assoc]
  let initSt : List TrackedLiveState := tr.tracked.map (fun (t : TrackedSurfaceTrace) => {
    handle := t.handle, owningId := t.owningId,
    crossFrameDiscardMask := t.crossFrameDiscardMask, liveMask := 0xf })
  have hInitTrack : ∃ (t0 : TrackedLiveState), initSt.find?
      (fun x => x.handle == getNatAt ev1.rtHandles s 0) = some t0 ∧ t0.owningId = ts.owningId := by
    have hMapFind : ∀ (xs : List TrackedSurfaceTrace),
        xs.find? (fun x => x.handle == getNatAt ev1.rtHandles s 0) = some ts →
        (xs.map (fun (t : TrackedSurfaceTrace) => ({
          handle := t.handle, owningId := t.owningId,
          crossFrameDiscardMask := t.crossFrameDiscardMask, liveMask := 0xf } : TrackedLiveState))).find?
          (fun x => x.handle == getNatAt ev1.rtHandles s 0) =
        some { handle := ts.handle, owningId := ts.owningId,
               crossFrameDiscardMask := ts.crossFrameDiscardMask, liveMask := 0xf } := by
      intro xs
      induction xs with
      | nil => intro hx; simp at hx
      | cons hd tl ih =>
        intro hx
        simp only [List.find?_cons] at hx
        simp only [List.map_cons, List.find?_cons]
        cases hb : (hd.handle == getNatAt ev1.rtHandles s 0) with
        | true =>
          simp only [hb] at hx ⊢
          injection hx with heq; rw [heq]
        | false =>
          simp only [hb] at hx ⊢
          exact ih hx
    exact ⟨_, hMapFind tr.tracked hTrack, rfl⟩
  let pMid := suf.reverse.foldl
    (fun (p : List TrackedLiveState × List ExpectedEventHints) e =>
      let (s', x) := stepBackwardEvent p.1 e; (s', x :: p.2)) (initSt, [])
  obtain ⟨tMid, hFMid, hOMid⟩ := hStTrack suf.reverse initSt hInitTrack
  obtain ⟨tAfterEv2, hFAfter2, _, hBitAfter2⟩ :=
    stepBackwardEvent_marks_direct_reader_live pMid.1 ev2 (getNatAt ev1.rtHandles s 0) 1 tMid
      hFMid (by rwa [hOMid]) (Or.inl rfl) (by rwa [hOMid])
  have hLive1 : (getLiveByHandle (stepBackwardEvent pMid.1 ev2).1 (getNatAt ev1.rtHandles s 0) &&& 1) = 1 :=
    getLiveByHandle_of_find?_bit (by simp [hHNe]) hFAfter2 hBitAfter2
  -- Extract checkSingleDagEvent i ev1 exp = .ok ()
  have hZipMem : ((ev1, (stepBackwardEvent (stepBackwardEvent pMid.1 ev2).1 ev1).2), i) ∈
      (tr.events.zip (refRunBackwardLiveness tr)).zipIdx := by
    have hExpI : (refRunBackwardLiveness tr)[i]? =
        some (stepBackwardEvent (stepBackwardEvent pMid.1 ev2).1 ev1).2 := by
      unfold refRunBackwardLiveness
      rw [hEvEq]
      have hP := hFoldStep pre suf initSt []
      rw [hPreLen] at hP
      exact hP
    rw [List.mem_iff_getElem?]
    refine ⟨i, ?_⟩
    have hZlen : (tr.events.zip (refRunBackwardLiveness tr)).length = tr.events.length := by
      rw [List.length_zip, hRefEq, Nat.min_self]
    have hiLt : i < tr.events.length := by omega
    have hE1 : tr.events[i]'hiLt = ev1 := by
      rw [List.getElem?_eq_getElem hiLt] at hEv1; exact Option.some.inj hEv1
    have hE2 : (refRunBackwardLiveness tr)[i]'(by omega) =
        (stepBackwardEvent (stepBackwardEvent pMid.1 ev2).1 ev1).2 := by
      rw [List.getElem?_eq_getElem (by omega)] at hExpI; exact Option.some.inj hExpI
    simp [hZlen, hiLt, hE1, hE2]
  have hOkI := hAll _ hZipMem
  have hCheckOk : checkSingleDagEvent i ev1 (stepBackwardEvent (stepBackwardEvent pMid.1 ev2).1 ev1).2 = .ok () := by
    dsimp only at hOkI
    cases hc : checkSingleDagEvent i ev1 (stepBackwardEvent (stepBackwardEvent pMid.1 ev2).1 ev1).2 with
    | ok _ => rfl
    | error _ => rw [hc] at hOkI; cases hOkI
  -- Now unfold stepBackwardEvent on ev1 (.pass) and check colorDiscardMask lacks bit s!
  unfold checkSingleDagEvent at hCheckOk
  rw [hPass] at hCheckOk
  dsimp only at hCheckOk
  by_cases hV : !ev1.claimedValid
  · simp [hV] at hCheckOk
  · simp only [hV, Bool.false_eq_true, ↓reduceIte] at hCheckOk
    by_cases hNeq : ev1.claimedColorDiscardMask !=
        (stepBackwardEvent (stepBackwardEvent pMid.1 ev2).1 ev1).2.colorDiscardMask
    · simp [hNeq] at hCheckOk
    · have hMaskEq : ev1.claimedColorDiscardMask =
          (stepBackwardEvent (stepBackwardEvent pMid.1 ev2).1 ev1).2.colorDiscardMask := by
        cases hb : (ev1.claimedColorDiscardMask ==
            (stepBackwardEvent (stepBackwardEvent pMid.1 ev2).1 ev1).2.colorDiscardMask) <;> simp_all
      rw [hMaskEq] at hDisc
      rw [passColorDiscardMask_no_bit (stepBackwardEvent pMid.1 ev2).1 ev1 s hPass hNoCont hLive1] at hDisc
      cases hDisc

end Dxmt9TbdrValidator
