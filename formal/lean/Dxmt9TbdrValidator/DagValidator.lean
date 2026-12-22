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
  st.map (fun s => { s with liveMask := 0x7 })

private def setLiveByOwningId (st : List TrackedLiveState) (owningId mask : Nat) : List TrackedLiveState :=
  if owningId == 0 then st
  else st.map (fun s => if s.owningId == owningId then { s with liveMask := s.liveMask ||| mask } else s)

private def clearLiveByHandle (st : List TrackedLiveState) (handle mask : Nat) : List TrackedLiveState :=
  if handle == 0 then st
  else
    let inv := 0x7 ^^^ (mask &&& 0x7)
    st.map (fun s => if s.handle == handle then { s with liveMask := s.liveMask &&& inv } else s)

private def getLiveByHandle (st : List TrackedLiveState) (handle : Nat) : Nat :=
  if handle == 0 then 0x7
  else
    match st.find? (fun s => s.handle == handle) with
    | some s => s.liveMask
    | none => 0x7

private def computePostColorLiveBitset (st : List TrackedLiveState) : Nat :=
  (st.zipIdx).foldl (fun acc (s, idx) =>
    if (s.liveMask &&& 1) != 0 then acc ||| (1 <<< idx) else acc) 0

private def computePresentColorMask (ev : DagEventTrace) : Nat :=
  ((ev.rtHandles.take 4).zipIdx).foldl (fun acc (h, idx) =>
    if h != 0 then acc ||| (1 <<< idx) else acc) 0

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
    let st3 := st2.map fun t =>
      if t.crossFrameDiscardMask == 0 then t
      else
        let m0 := t.crossFrameDiscardMask &&& 0x7
        let m1 :=
          if !ev.presentSourceIsMsaa && ev.presentSourceOwningTex != 0 &&
              t.owningId == ev.presentSourceOwningTex then
            m0 &&& 6
          else m0
        { t with liveMask := t.liveMask &&& (0x7 ^^^ m1) }
    (st3, {})
  | .barrier =>
    (setAllLive st, {})
  | .surfaceOp =>
    let st1 :=
      if ev.surfDstFullOverwrite && ev.surfDstHandle != 0 then
        clearLiveByHandle st ev.surfDstHandle 1
      else if ev.surfDstOwningTex != 0 then
        setLiveByOwningId st ev.surfDstOwningTex 0x7
      else st
    let st2 :=
      if ev.surfSrcOwningTex != 0 && !ev.surfSrcIsMsaaResolve then
        setLiveByOwningId st1 ev.surfSrcOwningTex 0x7
      else st1
    (st2, {})
  | .clear =>
    let st1 := (List.range 4).foldl (fun acc s =>
      let rtH := getNatAt ev.rtHandles s 0
      if rtH == 0 then acc
      else if (ev.clearPartialReadMask &&& 1) != 0 then
        setLiveByOwningId acc (getNatAt ev.rtOwningTex s 0) 1
      else if (ev.clearFullCoverageMask &&& 1) != 0 then
        clearLiveByHandle acc rtH 1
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
      else if refIsAliasedAttachment ev rtId || (getLiveByHandle st rtH &&& 1) != 0 then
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
          if rtH != 0 then clearLiveByHandle acc rtH 1 else acc) st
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
    let st1 := (List.range 4).foldl (fun acc s =>
      let rtH := getNatAt ev.rtHandles s 0
      if rtH == 0 then acc
      else if (ev.pendingClearAspects &&& 1) != 0 then
        clearLiveByHandle acc rtH 1
      else if !hasBit stripped s || ev.openAtChunkEnd then
        setLiveByOwningId acc (getNatAt ev.rtOwningTex s 0) 1
      else acc) stCont
    let hasColorRt := (ev.rtHandles.take 4).any (· != 0)
    let st2 :=
      if ev.dsHandle == 0 then st1
      else
        let mayReadD := !hasColorRt || ev.openAtChunkEnd || ev.usesDepth
        let mayReadS := (!hasColorRt && !ev.usesDepth) || ev.openAtChunkEnd || ev.usesStencil
        let sD :=
          if (ev.pendingClearAspects &&& 2) != 0 then clearLiveByHandle st1 ev.dsHandle 2
          else if mayReadD then setLiveByOwningId st1 ev.dsOwningTex 2
          else st1
        if (ev.pendingClearAspects &&& 4) != 0 then clearLiveByHandle sD ev.dsHandle 4
        else if mayReadS then setLiveByOwningId sD ev.dsOwningTex 4
        else sD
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
      liveMask := 0x7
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

/-- Soundness: an accepted `DagTrace` matches the independent backward liveness oracle. -/
theorem validateDagHints_sound (tr : DagTrace)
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

end Dxmt9TbdrValidator
