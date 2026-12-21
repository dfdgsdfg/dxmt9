import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.SymAst
import Dxmt9Semantics.D3dbcSemantics
import Dxmt9D3dbcValidator.D3dbcLang

/-!
# Certified D3DBC Front-End — Symbolic Lowering Normalizer (`F-SHADER-5.3`)

Pure core-only symbolic normalizer and exact soundness theorems used by
`LowerValidator` to verify D3DBC-to-SSA-IR lowering lane-by-lane.
-/

namespace Dxmt9D3dbcValidator

open Dxmt9AirValidator
open Dxmt9Semantics
open Dxmt9Semantics.D3dbc

/-- Minimal pure syntactic normalizer for D3DBC -> SSA IR lowering checks.
    Preserves `evalSymS O mm` unconditionally for every `ExtOracle` and `SymS`. -/
def normLowerSymS : SymS → SymS
  | .leaf l => .leaf l
  | .un .bNot a =>
    match normLowerSymS a with
    | .leaf (.bool b) => .leaf (.bool (!b))
    | a' => .un .bNot a'
  | .un op a => .un op (normLowerSymS a)
  | .bin op a b => .bin op (normLowerSymS a) (normLowerSymS b)
  | .tri .select c t f =>
    match normLowerSymS c, normLowerSymS t, normLowerSymS f with
    | .leaf (.bool true), t', _ => t'
    | .leaf (.bool false), _, f' => f'
    | c', t', f' => .tri .select c' t' f'
  | .tri op a b c => .tri op (normLowerSymS a) (normLowerSymS b) (normLowerSymS c)
  | .dot2 a0 a1 b0 b1 =>
    .dot2 (normLowerSymS a0) (normLowerSymS a1) (normLowerSymS b0) (normLowerSymS b1)
  | .dot3 a0 a1 a2 b0 b1 b2 =>
    .dot3 (normLowerSymS a0) (normLowerSymS a1) (normLowerSymS a2)
          (normLowerSymS b0) (normLowerSymS b1) (normLowerSymS b2)
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3 =>
    .dot4 (normLowerSymS a0) (normLowerSymS a1) (normLowerSymS a2) (normLowerSymS a3)
          (normLowerSymS b0) (normLowerSymS b1) (normLowerSymS b2) (normLowerSymS b3)
  | .constFloat idx l => .constFloat (normLowerSymS idx) l
  | .rawStreamLoad s off t => .rawStreamLoad s (normLowerSymS off) t
  | .scratchLoad sid ver idx l => .scratchLoad sid ver (normLowerSymS idx) l
  | .sample m c0 c1 c2 c3 cl b hb sr hs d0 d1 d2 d3 d4 d5 dl =>
    .sample m (normLowerSymS c0) (normLowerSymS c1) (normLowerSymS c2) (normLowerSymS c3) cl
      (normLowerSymS b) hb (normLowerSymS sr) hs
      (normLowerSymS d0) (normLowerSymS d1) (normLowerSymS d2)
      (normLowerSymS d3) (normLowerSymS d4) (normLowerSymS d5) dl

def lowerSymEquiv (a b : SymS) : Bool :=
  decide (normLowerSymS a = normLowerSymS b)

theorem lowerSymEquiv_refl (a : SymS) : lowerSymEquiv a a = true := by
  simp [lowerSymEquiv]

theorem lowerSymEquiv_symm (a b : SymS) (h : lowerSymEquiv a b = true) :
    lowerSymEquiv b a = true := by
  simp only [lowerSymEquiv, decide_eq_true_eq] at h ⊢
  exact h.symm

/-- Universal exact soundness of `normLowerSymS` for every `ExtOracle`,
    `MathMode`, environment, and `SymS`. -/
theorem evalSymS_normLowerSymS (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal) :
    ∀ s : SymS,
      evalSymS O mm env irE scAt (normLowerSymS s) = evalSymS O mm env irE scAt s
  | .leaf _ => rfl
  | .un op a => by
    have ih := evalSymS_normLowerSymS O mm env irE scAt a
    cases op with
    | bNot =>
      simp only [normLowerSymS]
      cases h : normLowerSymS a with
      | leaf l =>
        cases l with
        | bool b =>
          rw [h] at ih
          simp only [evalSymS, ← ih, evalSymLeaf, evalSymUnary]
        | _ =>
          rw [h] at ih
          simp only [evalSymS, ← ih]
      | _ =>
        rw [h] at ih
        simp only [evalSymS, ← ih]
    | _ => simp only [normLowerSymS, evalSymS, ih]
  | .bin op a b => by
    simp only [normLowerSymS, evalSymS,
      evalSymS_normLowerSymS O mm env irE scAt a,
      evalSymS_normLowerSymS O mm env irE scAt b]
  | .tri op a b c => by
    have iha := evalSymS_normLowerSymS O mm env irE scAt a
    have ihb := evalSymS_normLowerSymS O mm env irE scAt b
    have ihc := evalSymS_normLowerSymS O mm env irE scAt c
    cases op with
    | select =>
      simp only [normLowerSymS]
      cases h : normLowerSymS a with
      | leaf l =>
        cases l with
        | bool bv =>
          rw [h] at iha
          cases bv <;> simp only [evalSymS, ← iha, evalSymLeaf, evalSymTernary, ihb, ihc]
        | _ =>
          rw [h] at iha
          simp only [evalSymS, ← iha, ihb, ihc]
      | _ =>
        rw [h] at iha
        simp only [evalSymS, ← iha, ihb, ihc]
    | _ => simp only [normLowerSymS, evalSymS, iha, ihb, ihc]
  | .dot2 a0 a1 b0 b1 => by
    simp only [normLowerSymS, evalSymS,
      evalSymS_normLowerSymS O mm env irE scAt a0,
      evalSymS_normLowerSymS O mm env irE scAt a1,
      evalSymS_normLowerSymS O mm env irE scAt b0,
      evalSymS_normLowerSymS O mm env irE scAt b1]
  | .dot3 a0 a1 a2 b0 b1 b2 => by
    simp only [normLowerSymS, evalSymS,
      evalSymS_normLowerSymS O mm env irE scAt a0,
      evalSymS_normLowerSymS O mm env irE scAt a1,
      evalSymS_normLowerSymS O mm env irE scAt a2,
      evalSymS_normLowerSymS O mm env irE scAt b0,
      evalSymS_normLowerSymS O mm env irE scAt b1,
      evalSymS_normLowerSymS O mm env irE scAt b2]
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3 => by
    simp only [normLowerSymS, evalSymS,
      evalSymS_normLowerSymS O mm env irE scAt a0,
      evalSymS_normLowerSymS O mm env irE scAt a1,
      evalSymS_normLowerSymS O mm env irE scAt a2,
      evalSymS_normLowerSymS O mm env irE scAt a3,
      evalSymS_normLowerSymS O mm env irE scAt b0,
      evalSymS_normLowerSymS O mm env irE scAt b1,
      evalSymS_normLowerSymS O mm env irE scAt b2,
      evalSymS_normLowerSymS O mm env irE scAt b3]
  | .constFloat idx l => by
    simp only [normLowerSymS, evalSymS, evalSymS_normLowerSymS O mm env irE scAt idx]
  | .rawStreamLoad s off t => by
    simp only [normLowerSymS, evalSymS, evalSymS_normLowerSymS O mm env irE scAt off]
  | .scratchLoad sid ver idx l => by
    simp only [normLowerSymS, evalSymS, evalSymS_normLowerSymS O mm env irE scAt idx]
  | .sample m c0 c1 c2 c3 cl b hb sr hs d0 d1 d2 d3 d4 d5 dl => by
    simp only [normLowerSymS, evalSymS,
      evalSymS_normLowerSymS O mm env irE scAt c0,
      evalSymS_normLowerSymS O mm env irE scAt c1,
      evalSymS_normLowerSymS O mm env irE scAt c2,
      evalSymS_normLowerSymS O mm env irE scAt c3,
      evalSymS_normLowerSymS O mm env irE scAt b,
      evalSymS_normLowerSymS O mm env irE scAt sr,
      evalSymS_normLowerSymS O mm env irE scAt d0,
      evalSymS_normLowerSymS O mm env irE scAt d1,
      evalSymS_normLowerSymS O mm env irE scAt d2,
      evalSymS_normLowerSymS O mm env irE scAt d3,
      evalSymS_normLowerSymS O mm env irE scAt d4,
      evalSymS_normLowerSymS O mm env irE scAt d5]

theorem evalSymS_normLowerSymS_bNot_bool (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal) (b : Bool) :
    evalSymS O mm env irE scAt (normLowerSymS (.un .bNot (.leaf (.bool b)))) =
      evalSymS O mm env irE scAt (.un .bNot (.leaf (.bool b))) :=
  evalSymS_normLowerSymS O mm env irE scAt (.un .bNot (.leaf (.bool b)))

theorem evalSymS_normLowerSymS_select_true (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal) (t f : SymS) :
    evalSymS O mm env irE scAt (.tri .select (.leaf (.bool true)) t f) =
      evalSymS O mm env irE scAt t := by
  rfl

theorem evalSymS_normLowerSymS_select_false (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal) (t f : SymS) :
    evalSymS O mm env irE scAt (.tri .select (.leaf (.bool false)) t f) =
      evalSymS O mm env irE scAt f := by
  rfl

/-- Scalar fast-path soundness: when `src` broadcasts one lane across all 4
    lanes OR `dstMask` writes only a single lane `w`, reading that single lane
    produces the exact same value on every written lane `l`. -/
theorem evalSymS_scalarFastPath_eq_vector (srcLane : Nat → SVal) (op : SVal → SVal)
    (dstMask w l : Nat) (isBroadcast : Bool)
    (hWritten : (dstMask &&& (1 <<< l)) != 0)
    (hCond : (isBroadcast = true ∧ ∀ k, k < 4 → srcLane k = srcLane 0) ∨
             (isBroadcast = false ∧ ∀ k, (dstMask &&& (1 <<< k)) != 0 → k = w))
    (hLt : l < 4) :
    op (srcLane (if isBroadcast then 0 else w)) = op (srcLane l) := by
  rcases hCond with ⟨rfl, hb⟩ | ⟨rfl, hw⟩
  · simp [hb l hLt]
  · simp [hw l hWritten]

/-- Exact equivalence between `emitStrictMul4` IR expansion and `d3dStrictMulLane`. -/
theorem evalSymS_strictMul_eq_select (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a b : SymS) (xa xb : F32Bits)
    (ha : evalSymS O mm env irE scAt a = .vF32 xa)
    (hb : evalSymS O mm env irE scAt b = .vF32 xb) :
    evalSymS O mm env irE scAt
      (.tri .select
        (.bin .bOr (.bin (.fcmp .oeq) a (.leaf (.f32 bitsZeroF32)))
                   (.bin (.fcmp .oeq) b (.leaf (.f32 bitsZeroF32))))
        (.leaf (.f32 bitsZeroF32))
        (.bin (.fbin .mul false) a b)) =
      .vF32 (d3dStrictMulLane O xa xb) := by
  simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary, ha, hb, d3dStrictMulLane]
  cases O.fcmp .oeq xa bitsZeroF32 <;> cases O.fcmp .oeq xb bitsZeroF32 <;> rfl

/-- `LIT` specular gating agrees with `Dxmt9Semantics.D3dbc.semD3d9LitSpecularActive`. -/
theorem evalSymS_lit_specular_guard (sx sy : RatQ) :
    Dxmt9Semantics.D3dbc.semD3d9LitSpecularActive sx sy = true →
      RatQ.lt RatQ.zero sx ∧ RatQ.lt RatQ.zero sy :=
  Dxmt9Semantics.D3dbc.lit_specular_guarantees_positive_pow_base sx sy

/-- SM 1.x `TEXKILL` ignores `.w` while SM 2.0+ preserves all 4 mask bits. -/
theorem evalSymS_texkill_sm1_ignores_w (m : Fin 16) :
    (effectiveTexkillMask 1 m.val &&& 0x8) = 0 ∧
    effectiveTexkillMask 2 m.val = m.val := by
  have h := texkill_sm1_ignores_w_and_sm2_preserves_mask m
  exact ⟨beq_iff_eq.mp h.1, h.2.1⟩

/-- Every `ps_1_x` 4-bit shift scale is strictly positive (nonzero, sign-preserving). -/
theorem evalSymS_ps1_shift_scale (c : Fin 16) :
    (ps1ResultShiftScale c.val).num > 0 :=
  ps1_result_shift_positive_and_inverse.1 c

end Dxmt9D3dbcValidator
