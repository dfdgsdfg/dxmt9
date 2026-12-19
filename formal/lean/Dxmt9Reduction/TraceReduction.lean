import Dxmt9State.BindingShadow

namespace Dxmt9Reduction.TraceReduction

open Dxmt9State.BindingShadow

/-!
# Part A1 & A2: Trace-Level Safe Reductions for Binding Shadow & Constant Uploads

Proves unbounded semantic-preserving reduction (`eval (reduce trace) = eval trace`)
over arbitrary-length command traces:
- **A1 (`DirectBindingShadow`)**: Filtering an arbitrary D3D9 bind/draw trace through
  `DirectBindingShadow` elides redundant hardware binds (`countReducedBinds ≤ countRawBinds`)
  while keeping the observable `HwState` at every `Draw` identical (`HwObsEq`) to
  unreduced serial replay.
- **A2 (`ConstUpload`)**: Coalescing consecutive constant-register writes before a draw,
  trimming uploads to a shader's `usedMask` prefix, and skipping non-stale registers all
  preserve every register value read by the shader.
-/

/-! ### A1. Arbitrary-Length DirectBindingShadow Trace Reduction -/

/-- Exact hardware observational equivalence: all Metal-visible slots match, and on
non-null vertex streams (`handle ≠ 0`), offset and stride also match. -/
structure HwObsEq (a b : HwState) : Prop where
  pso : a.pso = b.pso
  constSlots : ∀ s, s < kConstStages → a.constSlots s = b.constSlots s
  vsBanks : ∀ k, k < kVsBankCount → a.vsBanks k = b.vsBanks k
  psBanks : ∀ k, k < kPsBankCount → a.psBanks k = b.psBanks k
  streams : ∀ s, s < kMaxStreams →
    (a.streams s).handle = (b.streams s).handle ∧
    ((a.streams s).handle ≠ 0 →
      (a.streams s).offset = (b.streams s).offset ∧
      (a.streams s).stride = (b.streams s).stride)
  fragTex : ∀ s, s < kMaxFragSamplers → a.fragTex s = b.fragTex s
  fragSamp : ∀ s, s < kMaxFragSamplers → a.fragSamp s = b.fragSamp s
  rasterizerInit : a.rasterizerInit = b.rasterizerInit
  rasterizer : a.rasterizer = b.rasterizer

theorem HwObsEq.refl (hw : HwState) : HwObsEq hw hw :=
  { pso := rfl
    constSlots := fun _ _ => rfl
    vsBanks := fun _ _ => rfl
    psBanks := fun _ _ => rfl
    streams := fun _ _ => ⟨rfl, fun _ => ⟨rfl, rfl⟩⟩
    fragTex := fun _ _ => rfl
    fragSamp := fun _ _ => rfl
    rasterizerInit := rfl
    rasterizer := rfl }

inductive BindCmd where
  | setPso (h : Nat)
  | setConst (stage h off : Nat)
  | setStream (slot h off stride : Nat)
  | setVsBank (bank gpuAddr : Nat)
  | setRast (r : RasterizerState)
  | resetPass
  | resetPassM4
  | invAuxFs0 (touched : Bool)
  | draw
  deriving Repr, DecidableEq, BEq

/-- Unreduced serial hardware execution (never elides any bind). -/
def stepSerial (hw : HwState) : BindCmd → HwState
  | .setPso h => applyPsoBind hw h true
  | .setConst stage h off => applyConstBind hw stage h off .setBuffer
  | .setStream slot h off stride => applyStreamBind hw slot h off stride .setBuffer
  | .setVsBank bank addr => applyVsBankBind hw bank addr true
  | .setRast r => { hw with rasterizerInit := true, rasterizer := r }
  | .resetPass => { hw with pso := 0, rasterizerInit := false }
  | .resetPassM4 => { hw with pso := 0, rasterizerInit := false }
  | .invAuxFs0 touched =>
    if touched then
      { hw with
        constSlots := fun s => if s == 1 then {} else hw.constSlots s
        fragTex := fun s => if s == 0 then 0 else hw.fragTex s
        fragSamp := fun s => if s == 0 then 0 else hw.fragSamp s }
    else
      { hw with
        constSlots := fun s => if s == 1 then {} else hw.constSlots s }
  | .draw => hw

/-- Reduced hardware execution guarded by `DirectBindingShadow`, returning
`(shadow', hw', emittedBindCount)`. -/
def stepReduced (sh : Shadow) (hw : HwState) : BindCmd → Shadow × HwState × Nat
  | .setPso h =>
    let (sh', emit) := decidePsoBind sh h
    (sh', applyPsoBind hw h emit, if emit then 1 else 0)
  | .setConst stage h off =>
    let (sh', act) := decideConstBind sh stage h off
    (sh', applyConstBind hw stage h off act, if act == .skip then 0 else 1)
  | .setStream slot h off stride =>
    let (sh', act) := decideStreamBind sh slot h off stride
    (sh', applyStreamBind hw slot h off stride act, if act == .skip then 0 else 1)
  | .setVsBank bank addr =>
    let (sh', emit) := decideVsBankBind sh bank addr
    (sh', applyVsBankBind hw bank addr emit, if emit then 1 else 0)
  | .setRast r =>
    let (sh', delta) := decideRasterizerBindDelta sh r
    (sh', applyRasterizerDelta hw r delta, if delta.any then 1 else 0)
  | .resetPass =>
    (Dxmt9State.BindingShadow.resetPass, { hw with pso := 0, rasterizerInit := false }, 0)
  | .resetPassM4 =>
    (resetPassPreserveMetal4Tables sh, { hw with pso := 0, rasterizerInit := false }, 0)
  | .invAuxFs0 touched =>
    (invalidateAuxFsSlot0 sh touched,
     if touched then
       { hw with
         constSlots := fun s => if s == 1 then {} else hw.constSlots s
         fragTex := fun s => if s == 0 then 0 else hw.fragTex s
         fragSamp := fun s => if s == 0 then 0 else hw.fragSamp s }
     else
       { hw with
         constSlots := fun s => if s == 1 then {} else hw.constSlots s },
     0)
  | .draw => (sh, hw, 0)

def runSerialDraws (hw : HwState) : List BindCmd → List HwState
  | [] => []
  | .draw :: rest => hw :: runSerialDraws hw rest
  | cmd :: rest => runSerialDraws (stepSerial hw cmd) rest

def runReducedDraws (sh : Shadow) (hw : HwState) : List BindCmd → List HwState
  | [] => []
  | .draw :: rest => hw :: runReducedDraws sh hw rest
  | cmd :: rest =>
    let (sh', hw', _) := stepReduced sh hw cmd
    runReducedDraws sh' hw' rest

def countRawBinds : List BindCmd → Nat
  | [] => 0
  | .setPso _ :: rest => 1 + countRawBinds rest
  | .setConst _ _ _ :: rest => 1 + countRawBinds rest
  | .setStream _ _ _ _ :: rest => 1 + countRawBinds rest
  | .setVsBank _ _ :: rest => 1 + countRawBinds rest
  | .setRast _ :: rest => 1 + countRawBinds rest
  | _ :: rest => countRawBinds rest

def countReducedBinds (sh : Shadow) (hw : HwState) : List BindCmd → Nat
  | [] => 0
  | cmd :: rest =>
    let (sh', hw', n) := stepReduced sh hw cmd
    n + countReducedBinds sh' hw' rest

/-- Pointwise observational equivalence on two lists of draw-time hardware states. -/
def DrawTracesObsEq : List HwState → List HwState → Prop
  | [], [] => True
  | a :: as, b :: bs => HwObsEq a b ∧ DrawTracesObsEq as bs
  | _, _ => False

private theorem stepReduced_refines_serial {sh : Shadow} {hwR hwS : HwState}
    (hInv : ShadowMatchesHw sh hwR) (hObs : HwObsEq hwR hwS) (cmd : BindCmd) :
    let res := stepReduced sh hwR cmd
    ShadowMatchesHw res.1 res.2.1 ∧ HwObsEq res.2.1 (stepSerial hwS cmd) := by
  cases cmd with
  | setPso h =>
    have hs := decidePsoBind_sound hInv h
    simp only [stepReduced, stepSerial]
    refine ⟨hs.1, ?_⟩
    have hsame : ∀ x : Bool,
        (applyPsoBind hwR h x).constSlots = hwR.constSlots ∧
        (applyPsoBind hwR h x).vsBanks = hwR.vsBanks ∧
        (applyPsoBind hwR h x).psBanks = hwR.psBanks ∧
        (applyPsoBind hwR h x).streams = hwR.streams ∧
        (applyPsoBind hwR h x).fragTex = hwR.fragTex ∧
        (applyPsoBind hwR h x).fragSamp = hwR.fragSamp ∧
        (applyPsoBind hwR h x).rasterizerInit = hwR.rasterizerInit ∧
        (applyPsoBind hwR h x).rasterizer = hwR.rasterizer := by
      intro x; cases x <;> exact ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩
    have ha := hsame (decidePsoBind sh h).2
    exact
      { pso := hs.2
        constSlots := fun s hlt => by rw [ha.1]; exact hObs.constSlots s hlt
        vsBanks := fun k hlt => by rw [ha.2.1]; exact hObs.vsBanks k hlt
        psBanks := fun k hlt => by rw [ha.2.2.1]; exact hObs.psBanks k hlt
        streams := fun s hlt => by rw [ha.2.2.2.1]; exact hObs.streams s hlt
        fragTex := fun s hlt => by rw [ha.2.2.2.2.1]; exact hObs.fragTex s hlt
        fragSamp := fun s hlt => by rw [ha.2.2.2.2.2.1]; exact hObs.fragSamp s hlt
        rasterizerInit := by rw [ha.2.2.2.2.2.2.1]; exact hObs.rasterizerInit
        rasterizer := by rw [ha.2.2.2.2.2.2.2]; exact hObs.rasterizer }
  | setConst stage h off =>
    have hs := decideConstBind_sound hInv stage h off
    simp only [stepReduced, stepSerial]
    refine ⟨hs.1, ?_⟩
    have hsame : ∀ a : BufferBindAction,
        (applyConstBind hwR stage h off a).pso = hwR.pso ∧
        (applyConstBind hwR stage h off a).vsBanks = hwR.vsBanks ∧
        (applyConstBind hwR stage h off a).psBanks = hwR.psBanks ∧
        (applyConstBind hwR stage h off a).streams = hwR.streams ∧
        (applyConstBind hwR stage h off a).fragTex = hwR.fragTex ∧
        (applyConstBind hwR stage h off a).fragSamp = hwR.fragSamp ∧
        (applyConstBind hwR stage h off a).rasterizerInit = hwR.rasterizerInit ∧
        (applyConstBind hwR stage h off a).rasterizer = hwR.rasterizer ∧
        (∀ s, s ≠ stage → (applyConstBind hwR stage h off a).constSlots s = hwR.constSlots s) := by
      intro a; cases a <;>
        exact ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, fun s hne => by
          simp [applyConstBind, hne]⟩
    have ha := hsame (decideConstBind sh stage h off).2
    exact
      { pso := by rw [ha.1]; exact hObs.pso
        constSlots := fun s hlt => by
          by_cases hse : s = stage
          · subst hse; simp only [applyConstBind, beq_self_eq_true, ↓reduceIte]; exact hs.2
          · rw [ha.2.2.2.2.2.2.2.2 s hse]
            simp only [applyConstBind, beq_false_of_ne hse, Bool.false_eq_true, ↓reduceIte]
            exact hObs.constSlots s hlt
        vsBanks := fun k hlt => by rw [ha.2.1]; exact hObs.vsBanks k hlt
        psBanks := fun k hlt => by rw [ha.2.2.1]; exact hObs.psBanks k hlt
        streams := fun s hlt => by rw [ha.2.2.2.1]; exact hObs.streams s hlt
        fragTex := fun s hlt => by rw [ha.2.2.2.2.1]; exact hObs.fragTex s hlt
        fragSamp := fun s hlt => by rw [ha.2.2.2.2.2.1]; exact hObs.fragSamp s hlt
        rasterizerInit := by rw [ha.2.2.2.2.2.2.1]; exact hObs.rasterizerInit
        rasterizer := by rw [ha.2.2.2.2.2.2.2.1]; exact hObs.rasterizer }
  | setStream slot h off stride =>
    have hs := decideStreamBind_sound hInv slot h off stride
    simp only [stepReduced, stepSerial]
    refine ⟨hs.1, ?_⟩
    have hsame : ∀ a : BufferBindAction,
        (applyStreamBind hwR slot h off stride a).pso = hwR.pso ∧
        (applyStreamBind hwR slot h off stride a).constSlots = hwR.constSlots ∧
        (applyStreamBind hwR slot h off stride a).vsBanks = hwR.vsBanks ∧
        (applyStreamBind hwR slot h off stride a).psBanks = hwR.psBanks ∧
        (applyStreamBind hwR slot h off stride a).fragTex = hwR.fragTex ∧
        (applyStreamBind hwR slot h off stride a).fragSamp = hwR.fragSamp ∧
        (applyStreamBind hwR slot h off stride a).rasterizerInit = hwR.rasterizerInit ∧
        (applyStreamBind hwR slot h off stride a).rasterizer = hwR.rasterizer ∧
        (∀ s, s ≠ slot → (applyStreamBind hwR slot h off stride a).streams s = hwR.streams s) := by
      intro a; cases a <;>
        exact ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, fun s hne => by
          simp [applyStreamBind, hne]⟩
    have ha := hsame (decideStreamBind sh slot h off stride).2
    exact
      { pso := by rw [ha.1]; exact hObs.pso
        constSlots := fun s hlt => by rw [ha.2.1]; exact hObs.constSlots s hlt
        vsBanks := fun k hlt => by rw [ha.2.2.1]; exact hObs.vsBanks k hlt
        psBanks := fun k hlt => by rw [ha.2.2.2.1]; exact hObs.psBanks k hlt
        streams := fun s hlt => by
          by_cases hse : s = slot
          · subst hse
            have hser : (applyStreamBind hwS s h off stride .setBuffer).streams s =
                { handle := h, offset := off, stride := stride, valid := true } := by
              simp [applyStreamBind]
            rw [hser]
            refine ⟨hs.2.1, fun hne => ?_⟩
            rw [hs.2.1] at hne
            exact hs.2.2 hne
          · rw [ha.2.2.2.2.2.2.2.2 s hse]
            simp only [applyStreamBind, beq_false_of_ne hse, Bool.false_eq_true, ↓reduceIte]
            exact hObs.streams s hlt
        fragTex := fun s hlt => by rw [ha.2.2.2.2.1]; exact hObs.fragTex s hlt
        fragSamp := fun s hlt => by rw [ha.2.2.2.2.2.1]; exact hObs.fragSamp s hlt
        rasterizerInit := by rw [ha.2.2.2.2.2.2.1]; exact hObs.rasterizerInit
        rasterizer := by rw [ha.2.2.2.2.2.2.2.1]; exact hObs.rasterizer }
  | setVsBank bank addr =>
    have hs := decideVsBankBind_sound hInv bank addr
    simp only [stepReduced, stepSerial]
    refine ⟨hs.1, ?_⟩
    have hsame : ∀ e : Bool,
        (applyVsBankBind hwR bank addr e).pso = hwR.pso ∧
        (applyVsBankBind hwR bank addr e).constSlots = hwR.constSlots ∧
        (applyVsBankBind hwR bank addr e).psBanks = hwR.psBanks ∧
        (applyVsBankBind hwR bank addr e).streams = hwR.streams ∧
        (applyVsBankBind hwR bank addr e).fragTex = hwR.fragTex ∧
        (applyVsBankBind hwR bank addr e).fragSamp = hwR.fragSamp ∧
        (applyVsBankBind hwR bank addr e).rasterizerInit = hwR.rasterizerInit ∧
        (applyVsBankBind hwR bank addr e).rasterizer = hwR.rasterizer ∧
        (∀ k, k ≠ bank → (applyVsBankBind hwR bank addr e).vsBanks k = hwR.vsBanks k) := by
      intro e; cases e <;>
        exact ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, fun k hne => by
          simp [applyVsBankBind, hne]⟩
    have ha := hsame (decideVsBankBind sh bank addr).2
    exact
      { pso := by rw [ha.1]; exact hObs.pso
        constSlots := fun s hlt => by rw [ha.2.1]; exact hObs.constSlots s hlt
        vsBanks := fun k hlt => by
          by_cases hke : k = bank
          · subst hke; simp only [applyVsBankBind, beq_self_eq_true, ↓reduceIte]; exact hs.2
          · rw [ha.2.2.2.2.2.2.2.2 k hke]
            simp only [applyVsBankBind, beq_false_of_ne hke, Bool.false_eq_true, ↓reduceIte]
            exact hObs.vsBanks k hlt
        psBanks := fun k hlt => by rw [ha.2.2.1]; exact hObs.psBanks k hlt
        streams := fun s hlt => by rw [ha.2.2.2.1]; exact hObs.streams s hlt
        fragTex := fun s hlt => by rw [ha.2.2.2.2.1]; exact hObs.fragTex s hlt
        fragSamp := fun s hlt => by rw [ha.2.2.2.2.2.1]; exact hObs.fragSamp s hlt
        rasterizerInit := by rw [ha.2.2.2.2.2.2.1]; exact hObs.rasterizerInit
        rasterizer := by rw [ha.2.2.2.2.2.2.2.1]; exact hObs.rasterizer }
  | setRast r =>
    have hs := decideRasterizerBindDelta_sound hInv r
    simp only [stepReduced, stepSerial]
    refine ⟨hs.1, ?_⟩
    exact
      { pso := hObs.pso
        constSlots := hObs.constSlots
        vsBanks := hObs.vsBanks
        psBanks := hObs.psBanks
        streams := hObs.streams
        fragTex := hObs.fragTex
        fragSamp := hObs.fragSamp
        rasterizerInit := hs.2.1
        rasterizer := hs.2.2 }
  | resetPass =>
    simp only [stepReduced, stepSerial]
    refine ⟨resetPass_matches_any_hw _, ?_⟩
    exact
      { pso := rfl
        constSlots := hObs.constSlots
        vsBanks := hObs.vsBanks
        psBanks := hObs.psBanks
        streams := hObs.streams
        fragTex := hObs.fragTex
        fragSamp := hObs.fragSamp
        rasterizerInit := rfl
        rasterizer := hObs.rasterizer }
  | resetPassM4 =>
    simp only [stepReduced, stepSerial]
    refine ⟨resetPassPreserveMetal4Tables_sound hInv 0 false hwR.rasterizer, ?_⟩
    exact
      { pso := rfl
        constSlots := hObs.constSlots
        vsBanks := hObs.vsBanks
        psBanks := hObs.psBanks
        streams := hObs.streams
        fragTex := hObs.fragTex
        fragSamp := hObs.fragSamp
        rasterizerInit := rfl
        rasterizer := hObs.rasterizer }
  | invAuxFs0 touched =>
    simp only [stepReduced, stepSerial]
    refine ⟨invalidateAuxFsSlot0_sound hInv touched {} 0 0, ?_⟩
    cases touched
    · exact
        { pso := hObs.pso
          constSlots := fun s hlt => by
            by_cases h1 : s = 1
            · subst h1; simp
            · simp only [beq_false_of_ne h1, Bool.false_eq_true, ↓reduceIte]
              exact hObs.constSlots s hlt
          vsBanks := hObs.vsBanks
          psBanks := hObs.psBanks
          streams := hObs.streams
          fragTex := hObs.fragTex
          fragSamp := hObs.fragSamp
          rasterizerInit := hObs.rasterizerInit
          rasterizer := hObs.rasterizer }
    · exact
        { pso := hObs.pso
          constSlots := fun s hlt => by
            by_cases h1 : s = 1
            · subst h1; simp
            · simp only [beq_false_of_ne h1, Bool.false_eq_true, ↓reduceIte]
              exact hObs.constSlots s hlt
          vsBanks := hObs.vsBanks
          psBanks := hObs.psBanks
          streams := hObs.streams
          fragTex := fun s hlt => by
            by_cases h0 : s = 0
            · subst h0; simp
            · simp only [beq_false_of_ne h0, Bool.false_eq_true, ↓reduceIte]
              exact hObs.fragTex s hlt
          fragSamp := fun s hlt => by
            by_cases h0 : s = 0
            · subst h0; simp
            · simp only [beq_false_of_ne h0, Bool.false_eq_true, ↓reduceIte]
              exact hObs.fragSamp s hlt
          rasterizerInit := hObs.rasterizerInit
          rasterizer := hObs.rasterizer }
  | draw =>
    exact ⟨hInv, hObs⟩

/-- **Safe Binding-Trace Reduction Theorem**: For ANY arbitrary-length D3D9 command trace,
filtering binds through `DirectBindingShadow` produces observationally identical hardware
state at EVERY draw call (`DrawTracesObsEq`). -/
theorem shadow_trace_reduction_sound :
    ∀ (cmds : List BindCmd) (sh : Shadow) (hwR hwS : HwState),
      ShadowMatchesHw sh hwR →
      HwObsEq hwR hwS →
      DrawTracesObsEq (runReducedDraws sh hwR cmds) (runSerialDraws hwS cmds)
  | [], _, _, _, _, _ => trivial
  | .draw :: rest, sh, hwR, hwS, hInv, hObs =>
    ⟨hObs, shadow_trace_reduction_sound rest sh hwR hwS hInv hObs⟩
  | cmd :: rest, sh, hwR, hwS, hInv, hObs => by
    cases cmd with
    | draw => exact ⟨hObs, shadow_trace_reduction_sound rest sh hwR hwS hInv hObs⟩
    | setPso h =>
      have hStep := stepReduced_refines_serial hInv hObs (.setPso h)
      exact shadow_trace_reduction_sound rest _ _ _ hStep.1 hStep.2
    | setConst stage h off =>
      have hStep := stepReduced_refines_serial hInv hObs (.setConst stage h off)
      exact shadow_trace_reduction_sound rest _ _ _ hStep.1 hStep.2
    | setStream slot h off stride =>
      have hStep := stepReduced_refines_serial hInv hObs (.setStream slot h off stride)
      exact shadow_trace_reduction_sound rest _ _ _ hStep.1 hStep.2
    | setVsBank bank addr =>
      have hStep := stepReduced_refines_serial hInv hObs (.setVsBank bank addr)
      exact shadow_trace_reduction_sound rest _ _ _ hStep.1 hStep.2
    | setRast r =>
      have hStep := stepReduced_refines_serial hInv hObs (.setRast r)
      exact shadow_trace_reduction_sound rest _ _ _ hStep.1 hStep.2
    | resetPass =>
      have hStep := stepReduced_refines_serial hInv hObs .resetPass
      exact shadow_trace_reduction_sound rest _ _ _ hStep.1 hStep.2
    | resetPassM4 =>
      have hStep := stepReduced_refines_serial hInv hObs .resetPassM4
      exact shadow_trace_reduction_sound rest _ _ _ hStep.1 hStep.2
    | invAuxFs0 touched =>
      have hStep := stepReduced_refines_serial hInv hObs (.invAuxFs0 touched)
      exact shadow_trace_reduction_sound rest _ _ _ hStep.1 hStep.2

/-- **Non-Expansion Theorem**: Shadow reduction never emits more hardware binds than the
unreduced command trace. -/
theorem shadow_trace_reduction_non_expanding :
    ∀ (cmds : List BindCmd) (sh : Shadow) (hw : HwState),
      countReducedBinds sh hw cmds ≤ countRawBinds cmds
  | [], _, _ => Nat.le_refl 0
  | cmd :: rest, sh, hw => by
    have hbool : ∀ b : Bool, (if b then 1 else 0) ≤ 1 := by intro b; cases b <;> decide
    cases cmd with
    | setPso h =>
      simp only [countReducedBinds, countRawBinds, stepReduced]
      have hrec := shadow_trace_reduction_non_expanding rest (decidePsoBind sh h).1
        (applyPsoBind hw h (decidePsoBind sh h).2)
      have hb := hbool (decidePsoBind sh h).2
      omega
    | setConst stage h off =>
      simp only [countReducedBinds, countRawBinds, stepReduced]
      have hrec := shadow_trace_reduction_non_expanding rest (decideConstBind sh stage h off).1
        (applyConstBind hw stage h off (decideConstBind sh stage h off).2)
      have hb : (if ((decideConstBind sh stage h off).2 == .skip) = true then 0 else 1) ≤ 1 := by
        cases (decideConstBind sh stage h off).2 <;> decide
      omega
    | setStream slot h off stride =>
      simp only [countReducedBinds, countRawBinds, stepReduced]
      have hrec := shadow_trace_reduction_non_expanding rest (decideStreamBind sh slot h off stride).1
        (applyStreamBind hw slot h off stride (decideStreamBind sh slot h off stride).2)
      have hb : (if ((decideStreamBind sh slot h off stride).2 == .skip) = true then 0 else 1) ≤ 1 := by
        cases (decideStreamBind sh slot h off stride).2 <;> decide
      omega
    | setVsBank bank addr =>
      simp only [countReducedBinds, countRawBinds, stepReduced]
      have hrec := shadow_trace_reduction_non_expanding rest (decideVsBankBind sh bank addr).1
        (applyVsBankBind hw bank addr (decideVsBankBind sh bank addr).2)
      have hb := hbool (decideVsBankBind sh bank addr).2
      omega
    | setRast r =>
      simp only [countReducedBinds, countRawBinds, stepReduced]
      have hrec := shadow_trace_reduction_non_expanding rest (decideRasterizerBindDelta sh r).1
        (applyRasterizerDelta hw r (decideRasterizerBindDelta sh r).2)
      have hb := hbool (decideRasterizerBindDelta sh r).2.any
      omega
    | resetPass =>
      simp only [countReducedBinds, countRawBinds, stepReduced, Nat.zero_add]
      exact shadow_trace_reduction_non_expanding rest _ _
    | resetPassM4 =>
      simp only [countReducedBinds, countRawBinds, stepReduced, Nat.zero_add]
      exact shadow_trace_reduction_non_expanding rest _ _
    | invAuxFs0 touched =>
      simp only [countReducedBinds, countRawBinds, stepReduced, Nat.zero_add]
      exact shadow_trace_reduction_non_expanding rest _ _
    | draw =>
      simp only [countReducedBinds, countRawBinds, stepReduced, Nat.zero_add]
      exact shadow_trace_reduction_non_expanding rest _ _

/-! ### A2. Constant Write Coalescing & Prefix-Trim / Stale-Elision Soundness -/

abbrev RegFile := Nat → Nat

structure ConstWrite where
  reg : Nat
  val : Nat
  deriving Repr, DecidableEq, BEq

def applyConstWrite (rf : RegFile) (w : ConstWrite) : RegFile :=
  fun r => if r == w.reg then w.val else rf r

def evalConstWrites (rf : RegFile) : List ConstWrite → RegFile
  | [] => rf
  | w :: rest => evalConstWrites (applyConstWrite rf w) rest

/-- Coalesce writes by dropping earlier writes to any register overwritten later in the same
pre-draw batch (last-write-wins reduction). -/
def hasLaterWrite (reg : Nat) : List ConstWrite → Bool
  | [] => false
  | w :: rest => (w.reg == reg) || hasLaterWrite reg rest

def coalesceConstWrites : List ConstWrite → List ConstWrite
  | [] => []
  | w :: rest =>
    if hasLaterWrite w.reg rest then coalesceConstWrites rest
    else w :: coalesceConstWrites rest

private theorem evalConstWrites_overwrites_if_later :
    ∀ (ws : List ConstWrite) (rf1 rf2 : RegFile) (reg : Nat),
      hasLaterWrite reg ws = true →
      (∀ r, r ≠ reg → rf1 r = rf2 r) →
      ∀ r, evalConstWrites rf1 ws r = evalConstWrites rf2 ws r
  | [], _, _, _, h, _ => by simp [hasLaterWrite] at h
  | w :: rest, rf1, rf2, reg, hlat, hagree => by
    intro r
    unfold hasLaterWrite at hlat
    simp only [Bool.or_eq_true, beq_iff_eq] at hlat
    cases hlat with
    | inl hweq =>
      subst hweq
      have heqRf : applyConstWrite rf1 w = applyConstWrite rf2 w := by
        funext x
        unfold applyConstWrite
        by_cases hx : x = w.reg
        · subst hx; simp
        · simp only [beq_false_of_ne hx, Bool.false_eq_true, ↓reduceIte]
          exact hagree x hx
      simp only [evalConstWrites, heqRf]
    | inr hrest =>
      simp only [evalConstWrites]
      apply evalConstWrites_overwrites_if_later rest (applyConstWrite rf1 w) (applyConstWrite rf2 w)
        reg hrest
      intro x hxne
      unfold applyConstWrite
      by_cases hxw : x = w.reg
      · subst hxw; simp
      · simp only [beq_false_of_ne hxw, Bool.false_eq_true, ↓reduceIte]
        exact hagree x hxne

/-- **Safe Constant-Write Coalescing Theorem**: Dropping overwritten pre-draw writes
(`coalesceConstWrites`) preserves every register value while never increasing write count. -/
theorem coalesceConstWrites_sound :
    ∀ (ws : List ConstWrite) (rf : RegFile) (r : Nat),
      evalConstWrites rf (coalesceConstWrites ws) r = evalConstWrites rf ws r
  | [], _, _ => rfl
  | w :: rest, rf, r => by
    unfold coalesceConstWrites
    cases hl : hasLaterWrite w.reg rest
    · simp only [Bool.false_eq_true, ↓reduceIte, evalConstWrites]
      exact coalesceConstWrites_sound rest (applyConstWrite rf w) r
    · simp only [↓reduceIte, evalConstWrites]
      rw [coalesceConstWrites_sound rest rf r]
      exact evalConstWrites_overwrites_if_later rest rf (applyConstWrite rf w) w.reg hl
        (fun x hne => by simp [applyConstWrite, beq_false_of_ne hne]) r

theorem coalesceConstWrites_length_le :
    ∀ ws : List ConstWrite, (coalesceConstWrites ws).length ≤ ws.length
  | [] => Nat.le_refl 0
  | w :: rest => by
    unfold coalesceConstWrites
    have hrec := coalesceConstWrites_length_le rest
    cases hasLaterWrite w.reg rest <;> simp <;> omega

/-- Model of prefix-trimmed + stale-elided constant upload to GPU memory:
copies `cpu r` only for `r < trimLimit` where `stale r = true`, keeping `gpuPrev r` elsewhere. -/
def uploadTrimmedElided (cpu gpuPrev : RegFile) (stale : Nat → Bool) (trimLimit : Nat) : RegFile :=
  fun r => if r < trimLimit && stale r then cpu r else gpuPrev r

/-- **Safe Prefix-Trim & Stale-Elision Theorem**: If `trimLimit` covers every register read
by the shader (`usedMask r = true → r < trimLimit`) and every non-stale register already
matches `gpuPrev` (`stale r = false → gpuPrev r = cpu r`), then the trimmed/elided upload
produces the exact same value as a full upload on every register read by the shader. -/
theorem uploadTrimmedElided_preserves_used_reads
    {cpu gpuPrev : RegFile} {usedMask stale : Nat → Bool} {trimLimit : Nat}
    (hCover : ∀ r, usedMask r = true → r < trimLimit)
    (hStaleSound : ∀ r, stale r = false → gpuPrev r = cpu r) :
    ∀ r, usedMask r = true → uploadTrimmedElided cpu gpuPrev stale trimLimit r = cpu r := by
  intro r hused
  unfold uploadTrimmedElided
  have hlt : r < trimLimit := hCover r hused
  cases hs : stale r
  · simp only [decide_eq_true hlt, Bool.true_and, Bool.false_eq_true, ↓reduceIte]
    exact hStaleSound r hs
  · simp only [decide_eq_true hlt, Bool.true_and, ↓reduceIte]

end Dxmt9Reduction.TraceReduction
