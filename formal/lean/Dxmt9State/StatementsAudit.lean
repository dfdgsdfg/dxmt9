import Dxmt9State

/-!
# Pinned Headline Theorem Signatures for `Dxmt9State` (`R-VERIF-17.4`)
-/

-- R-VERIF-11.1: Draw-Time Direct Binding Shadow
example : ∀ (hw : Dxmt9State.BindingShadow.HwState),
    Dxmt9State.BindingShadow.ShadowMatchesHw Dxmt9State.BindingShadow.resetPass hw :=
  Dxmt9State.BindingShadow.resetPass_matches_any_hw

example : ∀ {sh : Dxmt9State.BindingShadow.Shadow} {hw : Dxmt9State.BindingShadow.HwState},
    Dxmt9State.BindingShadow.ShadowMatchesHw sh hw →
    ∀ (newPso : Nat) (newRastInit : Bool) (newRast : Dxmt9State.BindingShadow.RasterizerState),
    Dxmt9State.BindingShadow.ShadowMatchesHw
      (Dxmt9State.BindingShadow.resetPassPreserveMetal4Tables sh)
      { hw with pso := newPso, rasterizerInit := newRastInit, rasterizer := newRast } :=
  Dxmt9State.BindingShadow.resetPassPreserveMetal4Tables_sound

example : ∀ {sh : Dxmt9State.BindingShadow.Shadow} {hw : Dxmt9State.BindingShadow.HwState},
    Dxmt9State.BindingShadow.ShadowMatchesHw sh hw →
    ∀ (touchedTexSamp0 : Bool) (auxConst : Dxmt9State.BindingShadow.ConstSlot)
      (auxTex auxSamp : Nat),
    let hw' :=
      if touchedTexSamp0 then
        { hw with
          constSlots := fun s => if s == 1 then auxConst else hw.constSlots s
          fragTex := fun s => if s == 0 then auxTex else hw.fragTex s
          fragSamp := fun s => if s == 0 then auxSamp else hw.fragSamp s }
      else
        { hw with constSlots := fun s => if s == 1 then auxConst else hw.constSlots s }
    Dxmt9State.BindingShadow.ShadowMatchesHw
      (Dxmt9State.BindingShadow.invalidateAuxFsSlot0 sh touchedTexSamp0) hw' :=
  Dxmt9State.BindingShadow.invalidateAuxFsSlot0_sound

example : ∀ {sh : Dxmt9State.BindingShadow.Shadow} {hw : Dxmt9State.BindingShadow.HwState},
    Dxmt9State.BindingShadow.ShadowMatchesHw sh hw →
    ∀ (psoHandle : Nat),
    let res := Dxmt9State.BindingShadow.decidePsoBind sh psoHandle
    let hw' := Dxmt9State.BindingShadow.applyPsoBind hw psoHandle res.2
    Dxmt9State.BindingShadow.ShadowMatchesHw res.1 hw' ∧ hw'.pso = psoHandle :=
  Dxmt9State.BindingShadow.decidePsoBind_sound

example : ∀ {sh : Dxmt9State.BindingShadow.Shadow} {hw : Dxmt9State.BindingShadow.HwState},
    Dxmt9State.BindingShadow.ShadowMatchesHw sh hw →
    ∀ (stage handle offset : Nat),
    let res := Dxmt9State.BindingShadow.decideConstBind sh stage handle offset
    let hw' := Dxmt9State.BindingShadow.applyConstBind hw stage handle offset res.2
    Dxmt9State.BindingShadow.ShadowMatchesHw res.1 hw' ∧
      hw'.constSlots stage = { handle := handle, offset := offset } :=
  Dxmt9State.BindingShadow.decideConstBind_sound

example : ∀ {sh : Dxmt9State.BindingShadow.Shadow} {hw : Dxmt9State.BindingShadow.HwState},
    Dxmt9State.BindingShadow.ShadowMatchesHw sh hw →
    ∀ (slot handle offset stride : Nat),
    let res := Dxmt9State.BindingShadow.decideStreamBind sh slot handle offset stride
    let hw' := Dxmt9State.BindingShadow.applyStreamBind hw slot handle offset stride res.2
    Dxmt9State.BindingShadow.ShadowMatchesHw res.1 hw' ∧
    (hw'.streams slot).handle = handle ∧
    (handle ≠ 0 → (hw'.streams slot).offset = offset ∧ (hw'.streams slot).stride = stride) :=
  Dxmt9State.BindingShadow.decideStreamBind_sound

example : ∀ {sh : Dxmt9State.BindingShadow.Shadow} {hw : Dxmt9State.BindingShadow.HwState},
    Dxmt9State.BindingShadow.ShadowMatchesHw sh hw →
    ∀ (bank gpuAddr : Nat),
    let res := Dxmt9State.BindingShadow.decideVsBankBind sh bank gpuAddr
    let hw' := Dxmt9State.BindingShadow.applyVsBankBind hw bank gpuAddr res.2
    Dxmt9State.BindingShadow.ShadowMatchesHw res.1 hw' ∧ hw'.vsBanks bank = gpuAddr :=
  Dxmt9State.BindingShadow.decideVsBankBind_sound

example : ∀ {sh : Dxmt9State.BindingShadow.Shadow} {hw : Dxmt9State.BindingShadow.HwState},
    Dxmt9State.BindingShadow.ShadowMatchesHw sh hw →
    ∀ (next : Dxmt9State.BindingShadow.RasterizerState),
    let res := Dxmt9State.BindingShadow.decideRasterizerBindDelta sh next
    let hw' := Dxmt9State.BindingShadow.applyRasterizerDelta hw next res.2
    Dxmt9State.BindingShadow.ShadowMatchesHw res.1 hw' ∧
      hw'.rasterizerInit = true ∧ hw'.rasterizer = next :=
  Dxmt9State.BindingShadow.decideRasterizerBindDelta_sound

example : ∀ (sh : Dxmt9State.BindingShadow.Shadow) (psoHandle : Nat),
    Dxmt9State.BindingShadow.decidePsoBindScalar sh.lastBoundPso psoHandle =
      (Dxmt9State.BindingShadow.decidePsoBind sh psoHandle).2 :=
  Dxmt9State.BindingShadow.decidePsoBindScalar_eq

example : ∀ (sh : Dxmt9State.BindingShadow.Shadow) (stage handle offset : Nat),
    stage < Dxmt9State.BindingShadow.kConstStages →
    let cur := sh.constSlots stage
    Dxmt9State.BindingShadow.decideConstSlotBindAction cur.handle cur.offset handle offset =
      (Dxmt9State.BindingShadow.decideConstBind sh stage handle offset).2 :=
  Dxmt9State.BindingShadow.decideConstSlotBindAction_eq

example : ∀ (sh : Dxmt9State.BindingShadow.Shadow) (slot handle offset stride : Nat),
    slot < Dxmt9State.BindingShadow.kMaxStreams →
    let cur := sh.streams slot
    Dxmt9State.BindingShadow.decideStreamSlotBindAction
      cur.valid cur.handle cur.offset cur.stride handle offset stride =
      (Dxmt9State.BindingShadow.decideStreamBind sh slot handle offset stride).2 :=
  Dxmt9State.BindingShadow.decideStreamSlotBindAction_eq

example : ∀ (sh : Dxmt9State.BindingShadow.Shadow) (bank gpuAddr : Nat),
    bank < Dxmt9State.BindingShadow.kVsBankCount →
    let cur := sh.vsBanks bank
    Dxmt9State.BindingShadow.decideSimpleHandleSlotBind cur.valid cur.gpuAddr gpuAddr =
      (Dxmt9State.BindingShadow.decideVsBankBind sh bank gpuAddr).2 :=
  Dxmt9State.BindingShadow.decideSimpleHandleSlotBind_vsBank_eq

example : ∀ (sh : Dxmt9State.BindingShadow.Shadow)
    (next : Dxmt9State.BindingShadow.RasterizerState),
    Dxmt9State.BindingShadow.decideRasterizerDeltaScalar sh.hasRasterizer
      sh.lastRasterizer.fillMode sh.lastRasterizer.cullMode
      sh.lastRasterizer.depthBiasBits sh.lastRasterizer.slopeBiasBits
      sh.lastRasterizer.depthClipMode
      next.fillMode next.cullMode next.depthBiasBits next.slopeBiasBits
      next.depthClipMode =
      (Dxmt9State.BindingShadow.decideRasterizerBindDelta sh next).2 :=
  Dxmt9State.BindingShadow.decideRasterizerDeltaScalar_eq

-- R-VERIF-11.2: Direct PSO Memo
example : ∀ {Input : Type} (oracle : Input → Dxmt9State.PsoMemo.DirectPsoReady) (d : Input),
    Dxmt9State.PsoMemo.MemoValid oracle (Dxmt9State.PsoMemo.Memo.empty d) :=
  Dxmt9State.PsoMemo.memo_empty_valid

example : ∀ {Input : Type} (oracle : Input → Dxmt9State.PsoMemo.DirectPsoReady)
    (m : Dxmt9State.PsoMemo.Memo Input),
    Dxmt9State.PsoMemo.MemoValid oracle (Dxmt9State.PsoMemo.Memo.clear m) :=
  Dxmt9State.PsoMemo.memo_clear_valid

example : ∀ {Input : Type} (setIdx : Input → Nat)
    (m : Dxmt9State.PsoMemo.Memo Input) (input : Input)
    (ready : Dxmt9State.PsoMemo.DirectPsoReady),
    ready.handle = 0 →
    Dxmt9State.PsoMemo.Memo.insert setIdx m input ready = m :=
  Dxmt9State.PsoMemo.memo_insert_zero_noop

example : ∀ {Input : Type} (setIdx : Input → Nat)
    (oracle : Input → Dxmt9State.PsoMemo.DirectPsoReady)
    {m : Dxmt9State.PsoMemo.Memo Input},
    Dxmt9State.PsoMemo.MemoValid oracle m →
    ∀ (input : Input) (ready : Dxmt9State.PsoMemo.DirectPsoReady),
    (ready.handle ≠ 0 → ready = oracle input) →
    Dxmt9State.PsoMemo.MemoValid oracle
      (Dxmt9State.PsoMemo.Memo.insert setIdx m input ready) :=
  Dxmt9State.PsoMemo.memo_insert_preserves_valid

example : ∀ {Input : Type} [DecidableEq Input] (setIdx : Input → Nat)
    (oracle : Input → Dxmt9State.PsoMemo.DirectPsoReady)
    {m : Dxmt9State.PsoMemo.Memo Input},
    Dxmt9State.PsoMemo.MemoValid oracle m →
    ∀ {input : Input} {r : Dxmt9State.PsoMemo.DirectPsoReady},
    Dxmt9State.PsoMemo.Memo.find setIdx m input = some r →
    r.handle ≠ 0 ∧ r = oracle input :=
  Dxmt9State.PsoMemo.memo_find_sound

example : ∀ {Input : Type} [DecidableEq Input] (setIdx : Input → Nat)
    (m : Dxmt9State.PsoMemo.Memo Input) (input : Input),
    let s := m.sets (setIdx input % Dxmt9State.PsoMemo.kSets)
    let w := Dxmt9State.PsoMemo.psoMemoLookupWay s.way0.pso.handle (s.way0.inputs == input)
      s.way1.pso.handle (s.way1.inputs == input)
    Dxmt9State.PsoMemo.Memo.find setIdx m input =
      if w == 1 then some s.way0.pso else if w == 2 then some s.way1.pso else none :=
  Dxmt9State.PsoMemo.psoMemoLookupWay_eq_find

example : ∀ (readyHandle : Nat) (nextBit : Bool),
    Dxmt9State.PsoMemo.psoMemoInsertTargetWay readyHandle nextBit = 0 ↔ readyHandle = 0 :=
  Dxmt9State.PsoMemo.psoMemoInsertTargetWay_zero_iff

example : ∀ {Tok Key : Type} [DecidableEq Tok]
    (entry : Dxmt9State.PsoMemo.FfpKeyCacheEntry Tok Key) (liveTok : Tok) (oracleKey : Key),
    (entry.valid = true → entry.key = oracleKey ∨ entry.token ≠ liveTok) →
    Dxmt9State.PsoMemo.ffpKeyCacheHit entry liveTok = true →
    entry.key = oracleKey :=
  Dxmt9State.PsoMemo.ffpKeyCache_hit_refines_oracle

example : ∀ {ProgBase VsKey PsKey : Type}
    [DecidableEq ProgBase] [DecidableEq VsKey] [DecidableEq PsKey]
    (setIdx : Dxmt9State.PsoMemo.UnifiedPsoInput ProgBase VsKey PsKey → Nat)
    (oracle : Dxmt9State.PsoMemo.UnifiedPsoInput ProgBase VsKey PsKey →
      Dxmt9State.PsoMemo.DirectPsoReady)
    {m : Dxmt9State.PsoMemo.Memo (Dxmt9State.PsoMemo.UnifiedPsoInput ProgBase VsKey PsKey)},
    Dxmt9State.PsoMemo.MemoValid oracle m →
    ∀ {input : Dxmt9State.PsoMemo.UnifiedPsoInput ProgBase VsKey PsKey}
      {r : Dxmt9State.PsoMemo.DirectPsoReady},
    Dxmt9State.PsoMemo.Memo.find setIdx m input = some r →
    r.handle ≠ 0 ∧ r = oracle input :=
  Dxmt9State.PsoMemo.unified_memo_find_sound

example : ∀ {ProgBase VsKey PsKey : Type}
    (a b : Dxmt9State.PsoMemo.UnifiedPsoInput ProgBase VsKey PsKey),
    (a.vsIsProg ≠ b.vsIsProg ∨ a.psIsProg ≠ b.psIsProg) →
    a ≠ b :=
  Dxmt9State.PsoMemo.unified_modes_never_collide

example :
    let tokFfpVs : Dxmt9State.PsoMemo.FfpPsCacheToken :=
      { resetGen := 1, rsKeyVer := 2, tssVer := 3, texShapeGen := 4,
        isPoint := false, hasProgVs := false }
    let tokProgVs : Dxmt9State.PsoMemo.FfpPsCacheToken :=
      { resetGen := 1, rsKeyVer := 2, tssVer := 3, texShapeGen := 4,
        isPoint := false, hasProgVs := true }
    let buggySameTok : Bool :=
      tokFfpVs.resetGen == tokProgVs.resetGen &&
      tokFfpVs.rsKeyVer == tokProgVs.rsKeyVer &&
      tokFfpVs.tssVer == tokProgVs.tssVer &&
      tokFfpVs.texShapeGen == tokProgVs.texShapeGen &&
      tokFfpVs.isPoint == tokProgVs.isPoint
    buggySameTok = true ∧ (tokFfpVs == tokProgVs) = false :=
  Dxmt9State.PsoMemo.buggy_omitting_hasProgVs_in_ffp_ps_cache_refuted

-- R-VERIF-11.3: PE Constant Dirty-Mask & Chunk-Cut Settlement
example : ∀ {Val : Type} (initVal : Nat → Val),
    Dxmt9State.ConstDirty.ConstInv Val initVal initVal {} :=
  Dxmt9State.ConstDirty.constInv_init

example : ∀ {Val : Type} {serial uploaded : Nat → Val}
    {sh : Dxmt9State.ConstDirty.DirtyShadow},
    Dxmt9State.ConstDirty.ConstInv Val serial uploaded sh →
    ∀ (start end_ : Nat) (newVals : Nat → Val),
    let clampedEnd := min end_ Dxmt9State.ConstDirty.kMaxRegisters
    let serial' := fun r => if start ≤ r && r < clampedEnd then newVals r else serial r
    Dxmt9State.ConstDirty.ConstInv Val serial' uploaded
      (Dxmt9State.ConstDirty.markDirtyRange sh start end_) :=
  Dxmt9State.ConstDirty.markDirtyRange_preserves_inv

example : ∀ {Val : Type} {serial uploaded : Nat → Val}
    {sh : Dxmt9State.ConstDirty.DirtyShadow},
    Dxmt9State.ConstDirty.ConstInv Val serial uploaded sh →
    ∀ (start end_ : Nat),
    let clampedEnd := min end_ Dxmt9State.ConstDirty.kMaxRegisters
    let uploaded' := fun r => if start ≤ r && r < clampedEnd then serial r else uploaded r
    Dxmt9State.ConstDirty.ConstInv Val serial uploaded'
      (Dxmt9State.ConstDirty.clearDirtyRange sh start end_) :=
  Dxmt9State.ConstDirty.clearDirtyRange_preserves_inv

example : ∀ {Val : Type} {serial uploaded : Nat → Val}
    {sh : Dxmt9State.ConstDirty.DirtyShadow},
    Dxmt9State.ConstDirty.ConstInv Val serial uploaded sh →
    ∀ (limit : Nat),
    let capped := min limit Dxmt9State.ConstDirty.kMaxRegisters
    match Dxmt9State.ConstDirty.dirtyRangeBelow sh limit with
    | none => ∀ r, r < capped → sh.bits r = false
    | some (lo, hi) =>
      lo < hi ∧ hi ≤ capped ∧
      sh.bits lo = true ∧ sh.bits (hi - 1) = true ∧
      ∀ r, r < capped → sh.bits r = true → lo ≤ r ∧ r < hi :=
  Dxmt9State.ConstDirty.dirtyRangeBelow_sound
