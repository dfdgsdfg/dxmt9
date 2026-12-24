import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9Semantics.D3dbcSemantics
import Dxmt9D3dbcValidator.D3dbcDecode

/-!
# Certified D3DBC Front-End — Independent Register-Machine Semantics (`F-SHADER-5.3`)

Independent fuel-bounded operational semantics `evalD3dbc` over a D3D9 register
file (`r#`, `a#`, `t#`, `o#`, `aL`, `p0`, `legacyTexm`, `padCount`, `discarded`).
Used as the source-side ground model for `validateD3dbcToIr`.
-/

namespace Dxmt9D3dbcValidator

open Dxmt9AirValidator
open Dxmt9Semantics.D3dbc

abbrev D3dRegKey := Nat × Nat -- (D3DRegisterKind ord, regIndex)

structure D3dbcState where
  regs : D3dRegKey → VecVal
  aL : UInt32
  preds : Nat → List Bool
  legacyTexm : VecVal
  padCount : Nat
  discarded : Bool
  outputs : List (Nat × VecVal)

def d3dDefaultVec4 : VecVal :=
  [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32]

def applyWriteMask4 (prev val : VecVal) (mask : Nat) : VecVal :=
  (List.range 4).map fun l =>
    if (mask &&& (1 <<< l)) != 0 then val.getD l .vUndef else prev.getD l .vUndef

def applyPredSelect4 (mask : List Bool) (val prev : VecVal) : VecVal :=
  (List.range 4).map fun l =>
    if mask.getD l false then val.getD l .vUndef else prev.getD l .vUndef

def d3dStrictMulLane (O : ExtOracle) (a b : F32Bits) : F32Bits :=
  if O.fcmp .oeq a bitsZeroF32 || O.fcmp .oeq b bitsZeroF32 then bitsZeroF32
  else O.fbin .mul false a b

def evalD3dSrcModLane (O : ExtOracle) (modCode : Nat) (x : F32Bits) : F32Bits :=
  match modCode with
  | 0  => x
  | 1  => O.fneg x
  | 2  => O.fbin .sub false x bitsHalfF32
  | 3  => O.fneg (O.fbin .sub false x bitsHalfF32)
  | 4  => O.fbin .sub false (O.fbin .mul false x 0x40000000) bitsOneF32
  | 5  => O.fneg (O.fbin .sub false (O.fbin .mul false x 0x40000000) bitsOneF32)
  | 6  => O.fbin .sub false bitsOneF32 x
  | 7  => O.fbin .mul false x 0x40000000
  | 8  => O.fneg (O.fbin .mul false x 0x40000000)
  | 11 => O.fabs x
  | 12 => O.fneg (O.fabs x)
  | 13 => if O.fcmp .une x bitsZeroF32 then bitsZeroF32 else bitsOneF32
  | _  => x

def evalD3dbcStep (_O : ExtOracle) (_strictFloat : Bool) (_prog : DecodedD3dbc)
    (st : D3dbcState) (pc : Nat) : Option (Nat × D3dbcState) :=
  if st.discarded then none
  else some (pc + 1, st)

/-- Fuel-bounded `pc + 1` step-advancement skeleton parameterized by an
    arbitrary `ExtOracle` and `strictFloat` mode (F16). Per-opcode register
    transitions are NOT yet implemented here; kernel-proved helper semantics
    cover `d3dStrictMulLane`, `applyWriteMask4`, `applyPredSelect4`, and
    `evalD3dSrcModLane`, while full opcode big-step simulation is future work. -/
def evalD3dbc (O : ExtOracle) (strictFloat : Bool) (prog : DecodedD3dbc)
    (st : D3dbcState) (pc : Nat) : Nat → EvalResult
  | 0 => .outOfFuel
  | fuel + 1 =>
    if st.discarded then .done { discarded := true, outputs := [] }
    else match prog.insts[pc]? with
    | none => .done { discarded := false, outputs := st.outputs }
    | some _ =>
      match evalD3dbcStep O strictFloat prog st pc with
      | none => .done { discarded := true, outputs := [] }
      | some (pc', st') => evalD3dbc O strictFloat prog st' pc' fuel

theorem evalD3dbc_fuel_mono (O : ExtOracle) (strictFloat : Bool) (prog : DecodedD3dbc)
    (st : D3dbcState) (pc f1 f2 : Nat) (obs : FinalObs)
    (hle : f1 ≤ f2) (h : evalD3dbc O strictFloat prog st pc f1 = .done obs) :
    evalD3dbc O strictFloat prog st pc f2 = .done obs := by
  induction f1 generalizing st pc f2 with
  | zero => simp [evalD3dbc] at h
  | succ n ih =>
    cases f2 with
    | zero => omega
    | succ m =>
      unfold evalD3dbc at h ⊢
      by_cases hd : st.discarded = true
      · simp only [hd, ↓reduceIte] at h ⊢; exact h
      · simp only [hd, Bool.false_eq_true, ↓reduceIte] at h ⊢
        split at h
        · exact h
        · split at h
          · exact h
          · exact ih _ _ m (by omega) h

theorem evalD3dbc_deterministic (O : ExtOracle) (strictFloat : Bool) (prog : DecodedD3dbc)
    (st : D3dbcState) (pc fuel : Nat) (o1 o2 : FinalObs)
    (h1 : evalD3dbc O strictFloat prog st pc fuel = .done o1)
    (h2 : evalD3dbc O strictFloat prog st pc fuel = .done o2) : o1 = o2 := by
  rw [h1] at h2
  exact EvalResult.done.inj h2

theorem evalD3dbcStrictMul_zero_absorbs (O : ExtOracle) (a b : F32Bits)
    (h : O.fcmp .oeq a bitsZeroF32 = true ∨ O.fcmp .oeq b bitsZeroF32 = true) :
    d3dStrictMulLane O a b = bitsZeroF32 := by
  unfold d3dStrictMulLane
  rcases h with ha | hb
  · simp [ha]
  · simp [hb]

theorem evalD3dbcWriteMask_preserves_unmasked (prev val : VecVal) (mask lane : Nat)
    (hLt : lane < 4) (hUn : (mask &&& (1 <<< lane)) = 0) :
    (applyWriteMask4 prev val mask).getD lane .vUndef = prev.getD lane .vUndef := by
  have hl : lane = 0 ∨ lane = 1 ∨ lane = 2 ∨ lane = 3 := by omega
  rcases hl with rfl | rfl | rfl | rfl
  · simp [applyWriteMask4, List.range, List.range.loop]
    intro hm; simp only [Nat.shiftLeft_zero, Nat.and_one_is_mod] at hUn; omega
  · simp only [applyWriteMask4, List.range, List.range.loop, List.map_cons, List.map_nil,
               List.getD_cons_succ, List.getD_cons_zero]
    change (if (mask &&& 2 != 0) = true then _ else _) = _
    have h2 : (mask &&& 2) = 0 := hUn
    simp [h2]
  · simp only [applyWriteMask4, List.range, List.range.loop, List.map_cons, List.map_nil,
               List.getD_cons_succ, List.getD_cons_zero]
    change (if (mask &&& 4 != 0) = true then _ else _) = _
    have h4 : (mask &&& 4) = 0 := hUn
    simp [h4]
  · simp only [applyWriteMask4, List.range, List.range.loop, List.map_cons, List.map_nil,
               List.getD_cons_succ, List.getD_cons_zero]
    change (if (mask &&& 8 != 0) = true then _ else _) = _
    have h8 : (mask &&& 8) = 0 := hUn
    simp [h8]

theorem evalD3dbcPredSelect_false_preserves_prev (pm : List Bool) (val prev : VecVal) (lane : Nat)
    (hLt : lane < 4) (hFalse : pm.getD lane false = false) :
    (applyPredSelect4 pm val prev).getD lane .vUndef = prev.getD lane .vUndef := by
  have hl : lane = 0 ∨ lane = 1 ∨ lane = 2 ∨ lane = 3 := by omega
  rcases hl with rfl | rfl | rfl | rfl <;>
    simp only [applyPredSelect4, List.range, List.range.loop, List.map_cons, List.map_nil,
               List.getD_cons_succ, List.getD_cons_zero] <;>
    simp_all [List.getD]

/-- Minimal D3DBC-specific oracle laws extending `Dxmt9AirValidator.LawfulOracle`. -/
structure LawfulD3dbcOracle (O : ExtOracle) : Prop extends LawfulOracle O where
  fneg_neg : ∀ x, O.fneg (O.fneg x) = x

theorem evalD3dbcSrcMod_neg_involutive (O : ExtOracle) (hLaw : LawfulD3dbcOracle O) (x : F32Bits) :
    evalD3dSrcModLane O 1 (evalD3dSrcModLane O 1 x) = x := by
  exact hLaw.fneg_neg x

end Dxmt9D3dbcValidator
