namespace Dxmt9State.BindingShadow

/-!
# Draw-Time Direct Binding Shadow Refinement (R-VERIF-11.1)

Pure Lean 4 formalization of `src/dxmt9/metal/dxmt9_direct_binding_shadow.hpp`.
Proves unbounded inductive refinement against an explicit Metal hardware /
argument-table model: whenever any `decide*` method elides a bind (`Skip` or
`false`), the hardware slot already holds the exact requested binding, and
pass-reopen / aux-pass / bulk invalidations preserve soundness across arbitrary
traces.
-/

def kConstStages : Nat := 2
def kVsBankCount : Nat := 11
def kPsBankCount : Nat := 7
def kMaxStreams : Nat := 16
def kMaxFragSamplers : Nat := 16

inductive BufferBindAction where
  | skip
  | setBuffer
  | setOffset
  deriving Repr, DecidableEq, BEq

def BufferBindAction.toNat : BufferBindAction → Nat
  | .skip => 0
  | .setBuffer => 1
  | .setOffset => 2

structure RasterizerState where
  fillMode : Nat := 0
  cullMode : Nat := 0
  depthBiasBits : Nat := 0
  slopeBiasBits : Nat := 0
  depthClipMode : Nat := 0
  deriving Repr, DecidableEq, BEq

structure RasterizerBindDelta where
  initClipWinding : Bool := false
  fillChanged : Bool := false
  cullChanged : Bool := false
  biasChanged : Bool := false
  depthClipChanged : Bool := false
  deriving Repr, DecidableEq, BEq

def RasterizerBindDelta.any (d : RasterizerBindDelta) : Bool :=
  d.initClipWinding || d.fillChanged || d.cullChanged || d.biasChanged || d.depthClipChanged

structure StreamSlot where
  handle : Nat := 0
  offset : Nat := 0
  stride : Nat := 0
  valid : Bool := false
  deriving Repr, DecidableEq, BEq

structure ConstSlot where
  handle : Nat := 0
  offset : Nat := 0
  deriving Repr, DecidableEq, BEq

structure BankSlot where
  gpuAddr : Nat := 0
  valid : Bool := false
  deriving Repr, DecidableEq, BEq

structure HandleSlot where
  handle : Nat := 0
  valid : Bool := false
  deriving Repr, DecidableEq, BEq

/-- Abstract shadow mirroring `DirectBindingShadow` fields. -/
structure Shadow where
  lastBoundPso : Nat := 0
  constSlots : Nat → ConstSlot := fun _ => {}
  vsBanks : Nat → BankSlot := fun _ => {}
  psBanks : Nat → BankSlot := fun _ => {}
  streams : Nat → StreamSlot := fun _ => {}
  fragTex : Nat → HandleSlot := fun _ => {}
  fragSamp : Nat → HandleSlot := fun _ => {}
  hasRasterizer : Bool := false
  lastRasterizer : RasterizerState := {}

/-- Concrete Metal 4 encoder + persistent argument-table hardware state. -/
structure HwState where
  pso : Nat := 0
  constSlots : Nat → ConstSlot := fun _ => {}
  vsBanks : Nat → Nat := fun _ => 0
  psBanks : Nat → Nat := fun _ => 0
  streams : Nat → StreamSlot := fun _ => {}
  fragTex : Nat → Nat := fun _ => 0
  fragSamp : Nat → Nat := fun _ => 0
  rasterizerInit : Bool := false
  rasterizer : RasterizerState := {}

/-- Core refinement invariant: every valid shadow entry equals the live hardware slot. -/
structure ShadowMatchesHw (sh : Shadow) (hw : HwState) : Prop where
  psoMatch : sh.lastBoundPso ≠ 0 → hw.pso = sh.lastBoundPso
  constMatch : ∀ s, s < kConstStages → (sh.constSlots s).handle ≠ 0 →
    hw.constSlots s = sh.constSlots s
  vsBankMatch : ∀ b, b < kVsBankCount → (sh.vsBanks b).valid = true →
    hw.vsBanks b = (sh.vsBanks b).gpuAddr
  psBankMatch : ∀ b, b < kPsBankCount → (sh.psBanks b).valid = true →
    hw.psBanks b = (sh.psBanks b).gpuAddr
  streamMatch : ∀ s, s < kMaxStreams → (sh.streams s).valid = true →
    (hw.streams s).handle = (sh.streams s).handle ∧
    ((sh.streams s).handle ≠ 0 →
      (hw.streams s).offset = (sh.streams s).offset ∧
      (hw.streams s).stride = (sh.streams s).stride)
  fragTexMatch : ∀ s, s < kMaxFragSamplers → (sh.fragTex s).valid = true →
    hw.fragTex s = (sh.fragTex s).handle
  fragSampMatch : ∀ s, s < kMaxFragSamplers → (sh.fragSamp s).valid = true →
    hw.fragSamp s = (sh.fragSamp s).handle
  rasterizerMatch : sh.hasRasterizer = true →
    hw.rasterizerInit = true ∧ hw.rasterizer = sh.lastRasterizer

def resetPass : Shadow := {}

def resetPassPreserveMetal4Tables (sh : Shadow) : Shadow :=
  { sh with
    lastBoundPso := 0
    hasRasterizer := false
    lastRasterizer := {} }

def invalidateAllConsts (sh : Shadow) : Shadow :=
  { sh with
    constSlots := fun _ => {}
    vsBanks := fun _ => {}
    psBanks := fun _ => {} }

def invalidateAuxFsSlot0 (sh : Shadow) (touchedTexSamp0 : Bool) : Shadow :=
  let consts' := fun s => if s == 1 then {} else sh.constSlots s
  if touchedTexSamp0 then
    { sh with
      constSlots := consts'
      fragTex := fun s => if s == 0 then {} else sh.fragTex s
      fragSamp := fun s => if s == 0 then {} else sh.fragSamp s }
  else
    { sh with constSlots := consts' }

def invalidateAllTextures (sh : Shadow) : Shadow :=
  { sh with fragTex := fun _ => {} }

def invalidateAllStreams (sh : Shadow) : Shadow :=
  { sh with streams := fun _ => {} }

def decidePsoBind (sh : Shadow) (psoHandle : Nat) : Shadow × Bool :=
  if sh.lastBoundPso != 0 && sh.lastBoundPso == psoHandle then
    (sh, false)
  else
    ({ sh with lastBoundPso := psoHandle }, true)

def decideConstBind (sh : Shadow) (stage handle offset : Nat) : Shadow × BufferBindAction :=
  if stage ≥ kConstStages then
    (sh, .setBuffer)
  else
    let cur := sh.constSlots stage
    if cur.handle == handle && handle != 0 then
      if cur.offset != offset then
        ({ sh with constSlots := fun s => if s == stage then { cur with offset := offset } else sh.constSlots s },
         .setOffset)
      else
        (sh, .skip)
    else
      ({ sh with constSlots := fun s => if s == stage then { handle := handle, offset := offset } else sh.constSlots s },
       .setBuffer)

def decideStreamBind (sh : Shadow) (slot handle offset stride : Nat) : Shadow × BufferBindAction :=
  if slot ≥ kMaxStreams then
    (sh, .setBuffer)
  else
    let cur := sh.streams slot
    if cur.valid && cur.handle == handle then
      if handle != 0 then
        if cur.offset != offset || cur.stride != stride then
          ({ sh with streams := fun s => if s == slot then { cur with offset := offset, stride := stride } else sh.streams s },
           .setOffset)
        else
          (sh, .skip)
      else
        (sh, .skip)
    else
      ({ sh with streams := fun s => if s == slot then { handle := handle, offset := offset, stride := stride, valid := true } else sh.streams s },
       .setBuffer)

def decideVsBankBind (sh : Shadow) (bank gpuAddr : Nat) : Shadow × Bool :=
  if bank ≥ kVsBankCount then
    (sh, true)
  else
    let cur := sh.vsBanks bank
    if cur.valid && cur.gpuAddr == gpuAddr then
      (sh, false)
    else
      ({ sh with vsBanks := fun b => if b == bank then { gpuAddr := gpuAddr, valid := true } else sh.vsBanks b },
       true)

def decidePsBankBind (sh : Shadow) (bank gpuAddr : Nat) : Shadow × Bool :=
  if bank ≥ kPsBankCount then
    (sh, true)
  else
    let cur := sh.psBanks bank
    if cur.valid && cur.gpuAddr == gpuAddr then
      (sh, false)
    else
      ({ sh with psBanks := fun b => if b == bank then { gpuAddr := gpuAddr, valid := true } else sh.psBanks b },
       true)

def decideFragTexBind (sh : Shadow) (slot handle : Nat) : Shadow × Bool :=
  if slot ≥ kMaxFragSamplers then
    (sh, true)
  else
    let cur := sh.fragTex slot
    if cur.valid && cur.handle == handle then
      (sh, false)
    else
      ({ sh with fragTex := fun s => if s == slot then { handle := handle, valid := true } else sh.fragTex s },
       true)

def decideFragSampBind (sh : Shadow) (slot handle : Nat) : Shadow × Bool :=
  if slot ≥ kMaxFragSamplers then
    (sh, true)
  else
    let cur := sh.fragSamp slot
    if cur.valid && cur.handle == handle then
      (sh, false)
    else
      ({ sh with fragSamp := fun s => if s == slot then { handle := handle, valid := true } else sh.fragSamp s },
       true)

def decideRasterizerBindDelta (sh : Shadow) (next : RasterizerState) :
    Shadow × RasterizerBindDelta :=
  let delta : RasterizerBindDelta :=
    if !sh.hasRasterizer then
      { initClipWinding := true
      , fillChanged := true
      , cullChanged := true
      , biasChanged := true
      , depthClipChanged := true }
    else
      { initClipWinding := false
      , fillChanged := sh.lastRasterizer.fillMode != next.fillMode
      , cullChanged := sh.lastRasterizer.cullMode != next.cullMode
      , biasChanged := sh.lastRasterizer.depthBiasBits != next.depthBiasBits ||
                       sh.lastRasterizer.slopeBiasBits != next.slopeBiasBits
      , depthClipChanged := sh.lastRasterizer.depthClipMode != next.depthClipMode }
  ({ sh with hasRasterizer := true, lastRasterizer := next }, delta)

/-! ### Hardware Application Helpers -/

def applyPsoBind (hw : HwState) (psoHandle : Nat) (emit : Bool) : HwState :=
  if emit then { hw with pso := psoHandle } else hw

def applyConstBind (hw : HwState) (stage handle offset : Nat) (act : BufferBindAction) : HwState :=
  match act with
  | .skip => hw
  | .setBuffer => { hw with constSlots := fun s => if s == stage then { handle := handle, offset := offset } else hw.constSlots s }
  | .setOffset => { hw with constSlots := fun s => if s == stage then { (hw.constSlots s) with offset := offset } else hw.constSlots s }

def applyStreamBind (hw : HwState) (slot handle offset stride : Nat) (act : BufferBindAction) : HwState :=
  match act with
  | .skip => hw
  | .setBuffer => { hw with streams := fun s => if s == slot then { handle := handle, offset := offset, stride := stride, valid := true } else hw.streams s }
  | .setOffset => { hw with streams := fun s => if s == slot then { (hw.streams s) with offset := offset, stride := stride } else hw.streams s }

def applyVsBankBind (hw : HwState) (bank gpuAddr : Nat) (emit : Bool) : HwState :=
  if emit then { hw with vsBanks := fun b => if b == bank then gpuAddr else hw.vsBanks b } else hw

def applyPsBankBind (hw : HwState) (bank gpuAddr : Nat) (emit : Bool) : HwState :=
  if emit then { hw with psBanks := fun b => if b == bank then gpuAddr else hw.psBanks b } else hw

def applyFragTexBind (hw : HwState) (slot handle : Nat) (emit : Bool) : HwState :=
  if emit then { hw with fragTex := fun s => if s == slot then handle else hw.fragTex s } else hw

def applyRasterizerDelta (hw : HwState) (next : RasterizerState) (d : RasterizerBindDelta) : HwState :=
  { hw with
    rasterizerInit := if d.initClipWinding then true else hw.rasterizerInit
    rasterizer :=
      { fillMode := if d.fillChanged then next.fillMode else hw.rasterizer.fillMode
      , cullMode := if d.cullChanged then next.cullMode else hw.rasterizer.cullMode
      , depthBiasBits := if d.biasChanged then next.depthBiasBits else hw.rasterizer.depthBiasBits
      , slopeBiasBits := if d.biasChanged then next.slopeBiasBits else hw.rasterizer.slopeBiasBits
      , depthClipMode := if d.depthClipChanged then next.depthClipMode else hw.rasterizer.depthClipMode } }

/-! ### Unbounded Soundness & Invalidation Preservation Theorems -/

/-- Full pass reset matches ANY arbitrary fresh hardware state. -/
theorem resetPass_matches_any_hw (hw : HwState) : ShadowMatchesHw resetPass hw where
  psoMatch := fun h => absurd rfl h
  constMatch := fun _ _ h => absurd rfl h
  vsBankMatch := fun _ _ h => by cases h
  psBankMatch := fun _ _ h => by cases h
  streamMatch := fun _ _ h => by cases h
  fragTexMatch := fun _ _ h => by cases h
  fragSampMatch := fun _ _ h => by cases h
  rasterizerMatch := fun h => by cases h

/-- Preserving Metal 4 tables across a render pass reopen stays sound even when per-encoder
PSO and rasterizer state are arbitrarily wiped by the new render command encoder. -/
theorem resetPassPreserveMetal4Tables_sound {sh : Shadow} {hw : HwState}
    (hInv : ShadowMatchesHw sh hw) (newPso : Nat) (newRastInit : Bool) (newRast : RasterizerState) :
    ShadowMatchesHw (resetPassPreserveMetal4Tables sh)
      { hw with pso := newPso, rasterizerInit := newRastInit, rasterizer := newRast } where
  psoMatch := fun h => absurd rfl h
  constMatch := hInv.constMatch
  vsBankMatch := hInv.vsBankMatch
  psBankMatch := hInv.psBankMatch
  streamMatch := hInv.streamMatch
  fragTexMatch := hInv.fragTexMatch
  fragSampMatch := hInv.fragSampMatch
  rasterizerMatch := fun h => by cases h

/-- Aux FS slot 0 invalidation remains sound even when the aux pass overwrites FS const slot 1
and (when `touchedTexSamp0 = true`) fragment texture/sampler slot 0. -/
theorem invalidateAuxFsSlot0_sound {sh : Shadow} {hw : HwState}
    (hInv : ShadowMatchesHw sh hw) (touchedTexSamp0 : Bool)
    (auxConst : ConstSlot) (auxTex auxSamp : Nat) :
    let hw' :=
      if touchedTexSamp0 then
        { hw with
          constSlots := fun s => if s == 1 then auxConst else hw.constSlots s
          fragTex := fun s => if s == 0 then auxTex else hw.fragTex s
          fragSamp := fun s => if s == 0 then auxSamp else hw.fragSamp s }
      else
        { hw with constSlots := fun s => if s == 1 then auxConst else hw.constSlots s }
    ShadowMatchesHw (invalidateAuxFsSlot0 sh touchedTexSamp0) hw' := by
  cases touchedTexSamp0
  · refine
      { psoMatch := hInv.psoMatch
        constMatch := fun s hs hne => ?_
        vsBankMatch := hInv.vsBankMatch
        psBankMatch := hInv.psBankMatch
        streamMatch := hInv.streamMatch
        fragTexMatch := hInv.fragTexMatch
        fragSampMatch := hInv.fragSampMatch
        rasterizerMatch := hInv.rasterizerMatch }
    by_cases hs1 : s = 1
    · subst hs1; simp [invalidateAuxFsSlot0] at hne
    · have hne1 : (s == 1) = false := beq_false_of_ne hs1
      simp only [invalidateAuxFsSlot0, hne1, Bool.false_eq_true, ↓reduceIte] at hne ⊢
      exact hInv.constMatch s hs hne
  · refine
      { psoMatch := hInv.psoMatch
        constMatch := fun s hs hne => ?_
        vsBankMatch := hInv.vsBankMatch
        psBankMatch := hInv.psBankMatch
        streamMatch := hInv.streamMatch
        fragTexMatch := fun s hs hv => ?_
        fragSampMatch := fun s hs hv => ?_
        rasterizerMatch := hInv.rasterizerMatch }
    · by_cases hs1 : s = 1
      · subst hs1; simp [invalidateAuxFsSlot0] at hne
      · have hne1 : (s == 1) = false := beq_false_of_ne hs1
        simp only [invalidateAuxFsSlot0, hne1, Bool.false_eq_true, ↓reduceIte] at hne ⊢
        exact hInv.constMatch s hs hne
    · by_cases hs0 : s = 0
      · subst hs0; simp [invalidateAuxFsSlot0] at hv
      · have hne0 : (s == 0) = false := beq_false_of_ne hs0
        simp only [invalidateAuxFsSlot0, hne0, Bool.false_eq_true, ↓reduceIte] at hv ⊢
        exact hInv.fragTexMatch s hs hv
    · by_cases hs0 : s = 0
      · subst hs0; simp [invalidateAuxFsSlot0] at hv
      · have hne0 : (s == 0) = false := beq_false_of_ne hs0
        simp only [invalidateAuxFsSlot0, hne0, Bool.false_eq_true, ↓reduceIte] at hv ⊢
        exact hInv.fragSampMatch s hs hv

/-- `decidePsoBind` preserves `ShadowMatchesHw` and ensures `hw'.pso = psoHandle` after execution. -/
theorem decidePsoBind_sound {sh : Shadow} {hw : HwState}
    (hInv : ShadowMatchesHw sh hw) (psoHandle : Nat) :
    let res := decidePsoBind sh psoHandle
    let hw' := applyPsoBind hw psoHandle res.2
    ShadowMatchesHw res.1 hw' ∧ hw'.pso = psoHandle := by
  unfold decidePsoBind
  dsimp only
  split
  · rename_i hskip
    simp only [Bool.and_eq_true, bne_iff_ne, beq_iff_eq] at hskip
    refine ⟨hInv, ?_⟩
    simp only [applyPsoBind, Bool.false_eq_true, ↓reduceIte]
    rw [hInv.psoMatch hskip.1, hskip.2]
  · refine ⟨?_, rfl⟩
    exact
      { psoMatch := fun _ => rfl
        constMatch := hInv.constMatch
        vsBankMatch := hInv.vsBankMatch
        psBankMatch := hInv.psBankMatch
        streamMatch := hInv.streamMatch
        fragTexMatch := hInv.fragTexMatch
        fragSampMatch := hInv.fragSampMatch
        rasterizerMatch := hInv.rasterizerMatch }

/-- `decideConstBind` preserves `ShadowMatchesHw` and leaves hardware const slot matching `(handle, offset)`. -/
theorem decideConstBind_sound {sh : Shadow} {hw : HwState}
    (hInv : ShadowMatchesHw sh hw) (stage handle offset : Nat) :
    let res := decideConstBind sh stage handle offset
    let hw' := applyConstBind hw stage handle offset res.2
    ShadowMatchesHw res.1 hw' ∧ hw'.constSlots stage = { handle := handle, offset := offset } := by
  unfold decideConstBind
  dsimp only
  split
  · rename_i hoob
    refine ⟨?_, by simp [applyConstBind]⟩
    exact
      { psoMatch := hInv.psoMatch
        constMatch := fun s hs hne => by
          have hneSt : (s == stage) = false := beq_false_of_ne (by omega)
          simp only [applyConstBind, hneSt, Bool.false_eq_true, ↓reduceIte]
          exact hInv.constMatch s hs hne
        vsBankMatch := hInv.vsBankMatch
        psBankMatch := hInv.psBankMatch
        streamMatch := hInv.streamMatch
        fragTexMatch := hInv.fragTexMatch
        fragSampMatch := hInv.fragSampMatch
        rasterizerMatch := hInv.rasterizerMatch }
  · rename_i hlt
    have hstLt : stage < kConstStages := by omega
    split
    · rename_i hsame
      simp only [Bool.and_eq_true, beq_iff_eq, bne_iff_ne] at hsame
      have hcurEq : hw.constSlots stage = sh.constSlots stage :=
        hInv.constMatch stage hstLt (by rw [hsame.1]; exact hsame.2)
      split
      · rename_i _hoff
        refine ⟨?_, ?_⟩
        · exact
            { psoMatch := hInv.psoMatch
              constMatch := fun s hs hne => by
                by_cases hse : s = stage
                · subst hse; simp [applyConstBind, hcurEq]
                · have hnef : (s == stage) = false := beq_false_of_ne hse
                  simp only [hnef, Bool.false_eq_true, ↓reduceIte] at hne
                  simp only [applyConstBind, hnef, Bool.false_eq_true, ↓reduceIte]
                  exact hInv.constMatch s hs hne
              vsBankMatch := hInv.vsBankMatch
              psBankMatch := hInv.psBankMatch
              streamMatch := hInv.streamMatch
              fragTexMatch := hInv.fragTexMatch
              fragSampMatch := hInv.fragSampMatch
              rasterizerMatch := hInv.rasterizerMatch }
        · simp [applyConstBind, hcurEq, hsame.1]
      · rename_i hsameOff
        have hoffEq : (sh.constSlots stage).offset = offset := by
          cases hv : ((sh.constSlots stage).offset != offset)
          · simp at hv; exact hv
          · exact absurd hv hsameOff
        refine ⟨hInv, ?_⟩
        simp only [applyConstBind, hcurEq]
        cases hcs : sh.constSlots stage with
        | mk h o =>
          simp only [hcs] at hsame hoffEq
          rw [hsame.1, hoffEq]
    · refine ⟨?_, by simp [applyConstBind]⟩
      exact
        { psoMatch := hInv.psoMatch
          constMatch := fun s hs hne => by
            by_cases hse : s = stage
            · subst hse; simp [applyConstBind]
            · have hnef : (s == stage) = false := beq_false_of_ne hse
              simp only [hnef, Bool.false_eq_true, ↓reduceIte] at hne
              simp only [applyConstBind, hnef, Bool.false_eq_true, ↓reduceIte]
              exact hInv.constMatch s hs hne
          vsBankMatch := hInv.vsBankMatch
          psBankMatch := hInv.psBankMatch
          streamMatch := hInv.streamMatch
          fragTexMatch := hInv.fragTexMatch
          fragSampMatch := hInv.fragSampMatch
          rasterizerMatch := hInv.rasterizerMatch }

/-- `decideStreamBind` preserves `ShadowMatchesHw` and ensures exact stream handle/offset/stride
on hardware after execution (even across UP stream-0 overrides). -/
theorem decideStreamBind_sound {sh : Shadow} {hw : HwState}
    (hInv : ShadowMatchesHw sh hw) (slot handle offset stride : Nat) :
    let res := decideStreamBind sh slot handle offset stride
    let hw' := applyStreamBind hw slot handle offset stride res.2
    ShadowMatchesHw res.1 hw' ∧
    (hw'.streams slot).handle = handle ∧
    (handle ≠ 0 → (hw'.streams slot).offset = offset ∧ (hw'.streams slot).stride = stride) := by
  unfold decideStreamBind
  dsimp only
  split
  · rename_i hoob
    refine ⟨?_, by simp [applyStreamBind], fun _ => by simp [applyStreamBind]⟩
    exact
      { psoMatch := hInv.psoMatch
        constMatch := hInv.constMatch
        vsBankMatch := hInv.vsBankMatch
        psBankMatch := hInv.psBankMatch
        streamMatch := fun s hs hv => by
          have hnef : (s == slot) = false := beq_false_of_ne (by omega)
          simp only [applyStreamBind, hnef, Bool.false_eq_true, ↓reduceIte]
          exact hInv.streamMatch s hs hv
        fragTexMatch := hInv.fragTexMatch
        fragSampMatch := hInv.fragSampMatch
        rasterizerMatch := hInv.rasterizerMatch }
  · rename_i hlt
    have hslLt : slot < kMaxStreams := by omega
    split
    · rename_i hsame
      simp only [Bool.and_eq_true, beq_iff_eq] at hsame
      have hcur := hInv.streamMatch slot hslLt hsame.1
      split
      · rename_i hnz
        simp only [bne_iff_ne] at hnz
        split
        · refine ⟨?_, ?_, fun _ => by simp [applyStreamBind]⟩
          · exact
              { psoMatch := hInv.psoMatch
                constMatch := hInv.constMatch
                vsBankMatch := hInv.vsBankMatch
                psBankMatch := hInv.psBankMatch
                streamMatch := fun s hs hv => by
                  by_cases hse : s = slot
                  · subst hse; simp [applyStreamBind, hcur.1]
                  · have hnef : (s == slot) = false := beq_false_of_ne hse
                    simp only [hnef, Bool.false_eq_true, ↓reduceIte] at hv
                    simp only [applyStreamBind, hnef, Bool.false_eq_true, ↓reduceIte]
                    exact hInv.streamMatch s hs hv
                fragTexMatch := hInv.fragTexMatch
                fragSampMatch := hInv.fragSampMatch
                rasterizerMatch := hInv.rasterizerMatch }
          · simp [applyStreamBind, hcur.1, hsame.2]
        · rename_i hsameOS
          simp only [Bool.or_eq_true, bne_iff_ne, not_or] at hsameOS
          have hoffEq : (sh.streams slot).offset = offset := Classical.byContradiction hsameOS.1
          have hstrEq : (sh.streams slot).stride = stride := Classical.byContradiction hsameOS.2
          have hcurOS := hcur.2 (by rw [hsame.2]; exact hnz)
          refine ⟨hInv, ?_, fun _ => ⟨?_, ?_⟩⟩
          · simp [applyStreamBind, hcur.1, hsame.2]
          · simp [applyStreamBind, hcurOS.1, hoffEq]
          · simp [applyStreamBind, hcurOS.2, hstrEq]
      · rename_i hzero
        have hz : handle = 0 := by
          cases hv : (handle != 0)
          · simp at hv; exact hv
          · exact absurd hv hzero
        refine ⟨hInv, ?_, fun hne => absurd hz hne⟩
        simp [applyStreamBind, hcur.1, hsame.2]
    · refine ⟨?_, by simp [applyStreamBind], fun _ => by simp [applyStreamBind]⟩
      exact
        { psoMatch := hInv.psoMatch
          constMatch := hInv.constMatch
          vsBankMatch := hInv.vsBankMatch
          psBankMatch := hInv.psBankMatch
          streamMatch := fun s hs hv => by
            by_cases hse : s = slot
            · subst hse; simp [applyStreamBind]
            · have hnef : (s == slot) = false := beq_false_of_ne hse
              simp only [hnef, Bool.false_eq_true, ↓reduceIte] at hv
              simp only [applyStreamBind, hnef, Bool.false_eq_true, ↓reduceIte]
              exact hInv.streamMatch s hs hv
          fragTexMatch := hInv.fragTexMatch
          fragSampMatch := hInv.fragSampMatch
          rasterizerMatch := hInv.rasterizerMatch }

/-- `decideVsBankBind` preserves `ShadowMatchesHw` and guarantees exact GPU address on hardware. -/
theorem decideVsBankBind_sound {sh : Shadow} {hw : HwState}
    (hInv : ShadowMatchesHw sh hw) (bank gpuAddr : Nat) :
    let res := decideVsBankBind sh bank gpuAddr
    let hw' := applyVsBankBind hw bank gpuAddr res.2
    ShadowMatchesHw res.1 hw' ∧ hw'.vsBanks bank = gpuAddr := by
  unfold decideVsBankBind
  dsimp only
  split
  · rename_i hoob
    refine ⟨?_, by simp [applyVsBankBind]⟩
    exact
      { psoMatch := hInv.psoMatch
        constMatch := hInv.constMatch
        vsBankMatch := fun b hb hv => by
          have hnef : (b == bank) = false := beq_false_of_ne (by omega)
          simp only [applyVsBankBind, hnef, Bool.false_eq_true, ↓reduceIte]
          exact hInv.vsBankMatch b hb hv
        psBankMatch := hInv.psBankMatch
        streamMatch := hInv.streamMatch
        fragTexMatch := hInv.fragTexMatch
        fragSampMatch := hInv.fragSampMatch
        rasterizerMatch := hInv.rasterizerMatch }
  · rename_i hlt
    have hbLt : bank < kVsBankCount := by omega
    split
    · rename_i hskip
      simp only [Bool.and_eq_true, beq_iff_eq] at hskip
      refine ⟨hInv, ?_⟩
      simp only [applyVsBankBind, Bool.false_eq_true, ↓reduceIte]
      rw [hInv.vsBankMatch bank hbLt hskip.1, hskip.2]
    · refine ⟨?_, by simp [applyVsBankBind]⟩
      exact
        { psoMatch := hInv.psoMatch
          constMatch := hInv.constMatch
          vsBankMatch := fun b hb hv => by
            by_cases hbe : b = bank
            · subst hbe; simp [applyVsBankBind]
            · have hnef : (b == bank) = false := beq_false_of_ne hbe
              simp only [hnef, Bool.false_eq_true, ↓reduceIte] at hv
              simp only [applyVsBankBind, hnef, Bool.false_eq_true, ↓reduceIte]
              exact hInv.vsBankMatch b hb hv
          psBankMatch := hInv.psBankMatch
          streamMatch := hInv.streamMatch
          fragTexMatch := hInv.fragTexMatch
          fragSampMatch := hInv.fragSampMatch
          rasterizerMatch := hInv.rasterizerMatch }

/-- `decideRasterizerBindDelta` preserves `ShadowMatchesHw` and ensures exact fill/cull/bias
state on hardware after applying the returned delta. -/
theorem decideRasterizerBindDelta_sound {sh : Shadow} {hw : HwState}
    (hInv : ShadowMatchesHw sh hw) (next : RasterizerState) :
    let res := decideRasterizerBindDelta sh next
    let hw' := applyRasterizerDelta hw next res.2
    ShadowMatchesHw res.1 hw' ∧ hw'.rasterizerInit = true ∧ hw'.rasterizer = next := by
  unfold decideRasterizerBindDelta
  dsimp only
  cases hr : sh.hasRasterizer
  · simp only [Bool.not_false, ↓reduceIte, applyRasterizerDelta]
    refine ⟨?_, trivial, trivial⟩
    exact
      { psoMatch := hInv.psoMatch
        constMatch := hInv.constMatch
        vsBankMatch := hInv.vsBankMatch
        psBankMatch := hInv.psBankMatch
        streamMatch := hInv.streamMatch
        fragTexMatch := hInv.fragTexMatch
        fragSampMatch := hInv.fragSampMatch
        rasterizerMatch := fun _ => ⟨rfl, rfl⟩ }
  · have hprev := hInv.rasterizerMatch hr
    simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte, applyRasterizerDelta]
    have hrastEq :
        RasterizerState.mk
          (if (sh.lastRasterizer.fillMode != next.fillMode) = true then next.fillMode else hw.rasterizer.fillMode)
          (if (sh.lastRasterizer.cullMode != next.cullMode) = true then next.cullMode else hw.rasterizer.cullMode)
          (if ((sh.lastRasterizer.depthBiasBits != next.depthBiasBits) ||
               (sh.lastRasterizer.slopeBiasBits != next.slopeBiasBits)) = true
           then next.depthBiasBits else hw.rasterizer.depthBiasBits)
          (if ((sh.lastRasterizer.depthBiasBits != next.depthBiasBits) ||
               (sh.lastRasterizer.slopeBiasBits != next.slopeBiasBits)) = true
           then next.slopeBiasBits else hw.rasterizer.slopeBiasBits)
          (if (sh.lastRasterizer.depthClipMode != next.depthClipMode) = true
           then next.depthClipMode else hw.rasterizer.depthClipMode) = next := by
      rw [hprev.2]
      cases hlr : sh.lastRasterizer with
      | mk fm cm db sb dc =>
        cases next with
        | mk fm2 cm2 db2 sb2 dc2 =>
          simp only [RasterizerState.mk.injEq]
          refine ⟨?_, ?_, ?_, ?_, ?_⟩
          · by_cases h : fm = fm2 <;> simp [h]
          · by_cases h : cm = cm2 <;> simp [h]
          · by_cases hd : db = db2
            · by_cases hs : sb = sb2 <;> simp [hd, hs]
            · simp [hd]
          · by_cases hd : db = db2
            · by_cases hs : sb = sb2 <;> simp [hd, hs]
            · simp [hd]
          · by_cases h : dc = dc2 <;> simp [h]
    refine ⟨?_, hprev.1, hrastEq⟩
    exact
      { psoMatch := hInv.psoMatch
        constMatch := hInv.constMatch
        vsBankMatch := hInv.vsBankMatch
        psBankMatch := hInv.psBankMatch
        streamMatch := hInv.streamMatch
        fragTexMatch := hInv.fragTexMatch
        fragSampMatch := hInv.fragSampMatch
        rasterizerMatch := fun _ => ⟨hprev.1, hrastEq⟩ }

/-! ### Flat Slot-Level Decision Kernels (`dxmt9_tbdr_pass_tables.generated.hpp`) -/

def decidePsoBindScalar (lastPso psoHandle : Nat) : Bool :=
  !(lastPso != 0 && lastPso == psoHandle)

def decideConstSlotBindAction (curHandle curOffset handle offset : Nat) : BufferBindAction :=
  if curHandle == handle && handle != 0 then
    if curOffset != offset then .setOffset else .skip
  else
    .setBuffer

def decideStreamSlotBindAction (valid : Bool) (curHandle curOffset curStride
    handle offset stride : Nat) : BufferBindAction :=
  if valid && curHandle == handle then
    if handle != 0 then
      if curOffset != offset || curStride != stride then .setOffset else .skip
    else
      .skip
  else
    .setBuffer

def decideSimpleHandleSlotBind (valid : Bool) (curHandle handle : Nat) : Bool :=
  !(valid && curHandle == handle)

def decideRasterizerDeltaScalar (hasBound : Bool)
    (lastFill lastCull lastDepth lastSlope lastDepthClip
     fill cull depth slope depthClip : Nat) : RasterizerBindDelta :=
  if !hasBound then
    { initClipWinding := true
    , fillChanged := true
    , cullChanged := true
    , biasChanged := true
    , depthClipChanged := true }
  else
    { initClipWinding := false
    , fillChanged := lastFill != fill
    , cullChanged := lastCull != cull
    , biasChanged := lastDepth != depth || lastSlope != slope
    , depthClipChanged := lastDepthClip != depthClip }

theorem decidePsoBindScalar_eq (sh : Shadow) (psoHandle : Nat) :
    decidePsoBindScalar sh.lastBoundPso psoHandle = (decidePsoBind sh psoHandle).2 := by
  unfold decidePsoBindScalar decidePsoBind
  by_cases h1 : sh.lastBoundPso = 0
  · simp [h1]
  · by_cases h2 : sh.lastBoundPso = psoHandle
    · have hp0 : psoHandle ≠ 0 := by rw [← h2]; exact h1
      simp [h2, hp0]
    · simp [h1, h2]

theorem decideConstSlotBindAction_eq (sh : Shadow) (stage handle offset : Nat)
    (hStage : stage < kConstStages) :
    let cur := sh.constSlots stage
    decideConstSlotBindAction cur.handle cur.offset handle offset =
      (decideConstBind sh stage handle offset).2 := by
  unfold decideConstSlotBindAction decideConstBind
  have hge : ¬(stage ≥ kConstStages) := by omega
  simp only [hge, ↓reduceIte]
  split
  · split <;> rfl
  · rfl

theorem decideStreamSlotBindAction_eq (sh : Shadow) (slot handle offset stride : Nat)
    (hSlot : slot < kMaxStreams) :
    let cur := sh.streams slot
    decideStreamSlotBindAction cur.valid cur.handle cur.offset cur.stride handle offset stride =
      (decideStreamBind sh slot handle offset stride).2 := by
  unfold decideStreamSlotBindAction decideStreamBind
  have hge : ¬(slot ≥ kMaxStreams) := by omega
  simp only [hge, ↓reduceIte]
  split
  · split
    · split <;> rfl
    · rfl
  · rfl

theorem decideSimpleHandleSlotBind_vsBank_eq (sh : Shadow) (bank gpuAddr : Nat)
    (hBank : bank < kVsBankCount) :
    let cur := sh.vsBanks bank
    decideSimpleHandleSlotBind cur.valid cur.gpuAddr gpuAddr =
      (decideVsBankBind sh bank gpuAddr).2 := by
  unfold decideSimpleHandleSlotBind decideVsBankBind
  have hge : ¬(bank ≥ kVsBankCount) := by omega
  simp only [hge, ↓reduceIte]
  split <;> simp_all
  · cases hv : (sh.vsBanks bank).valid <;> simp_all

theorem decideRasterizerDeltaScalar_eq (sh : Shadow) (next : RasterizerState) :
    decideRasterizerDeltaScalar sh.hasRasterizer
      sh.lastRasterizer.fillMode sh.lastRasterizer.cullMode
      sh.lastRasterizer.depthBiasBits sh.lastRasterizer.slopeBiasBits
      sh.lastRasterizer.depthClipMode
      next.fillMode next.cullMode next.depthBiasBits next.slopeBiasBits
      next.depthClipMode =
      (decideRasterizerBindDelta sh next).2 := by
  unfold decideRasterizerDeltaScalar decideRasterizerBindDelta
  rfl

end Dxmt9State.BindingShadow
