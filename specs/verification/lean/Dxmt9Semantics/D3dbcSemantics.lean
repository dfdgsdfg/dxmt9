import Dxmt9Semantics.Rat

/-!
# Phase B.4: D3DBC Source Modifiers, `ps_1_x` Result Shift & Special Opcode Soundness (`R-VERIF-26`)

Exact rational and algebraic proofs over:
- All 14 `D3DSPSM_*` source modifiers (`0..13`)
- All 16 `ps_1_x` 4-bit signed `resultShift` codes (`Fin 16`)
- `kD3DSIO_TEXKILL` SM 1.x (`.xyz`-only) vs SM 2.0+ (writemask) component selection
- `kD3DSIO_LIT` specular gating (`src.x > 0 ∧ src.y > 0`, preventing `pow(0, ≤0)` NaN/Inf)
-/

namespace Dxmt9Semantics.D3dbc

open RatQ

-- ============================================================================
-- 14 D3DBC Source Modifiers (`D3DSPSM_* 0..13`, `R-VERIF-26.1`)
-- ============================================================================

inductive D3dSrcMod where
  | none     -- 0
  | neg      -- 1
  | bias     -- 2
  | biasNeg  -- 3
  | sign     -- 4
  | signNeg  -- 5
  | comp     -- 6
  | x2       -- 7
  | x2Neg    -- 8
  | dz       -- 9
  | dw       -- 10
  | abs      -- 11
  | absNeg   -- 12
  | not      -- 13
  deriving DecidableEq, Repr

def d3dSrcModOfNat? : Nat → Option D3dSrcMod
  | 0  => some .none
  | 1  => some .neg
  | 2  => some .bias
  | 3  => some .biasNeg
  | 4  => some .sign
  | 5  => some .signNeg
  | 6  => some .comp
  | 7  => some .x2
  | 8  => some .x2Neg
  | 9  => some .dz
  | 10 => some .dw
  | 11 => some .abs
  | 12 => some .absNeg
  | 13 => some .not
  | _  => none

def ratHalf : RatQ := ⟨1, 2, by decide⟩
def ratTwo : RatQ := RatQ.ofInt 2

def ratAbs (x : RatQ) : RatQ :=
  if x.num < 0 then RatQ.neg x else x

/-- Scalar semantics of the 12 lane-wise `D3DSPSM_*` modifiers (all except
    projective `.dz` / `.dw` which divide by lane 2 / lane 3). -/
def evalLaneSrcMod (m : D3dSrcMod) (x : RatQ) : RatQ :=
  match m with
  | .none    => x
  | .neg     => RatQ.neg x
  | .bias    => RatQ.sub x ratHalf
  | .biasNeg => RatQ.neg (RatQ.sub x ratHalf)
  | .sign    => RatQ.sub (RatQ.mul x ratTwo) RatQ.one
  | .signNeg => RatQ.neg (RatQ.sub (RatQ.mul x ratTwo) RatQ.one)
  | .comp    => RatQ.sub RatQ.one x
  | .x2      => RatQ.mul x ratTwo
  | .x2Neg   => RatQ.neg (RatQ.mul x ratTwo)
  | .dz      => x
  | .dw      => x
  | .abs     => ratAbs x
  | .absNeg  => RatQ.neg (ratAbs x)
  | .not     => if x.num != 0 then RatQ.zero else RatQ.one

private theorem rat_eqv_of_cross (a b : RatQ) (h : a.num * (b.den : Int) = b.num * (a.den : Int)) :
    a ≈ b := h

/-- **R-VERIF-26.1 (1)**: Exact algebraic laws connecting D3D9 source modifiers:
    - `SIGN(x) = 2 * BIAS(x)` (`2x - 1 = 2(x - 1/2)`)
    - `COMP(COMP(x)) = x`
    - `NEG(NEG(x)) = x`
    - Paired `*Neg` modifiers equal exact negation of their base modifier. -/
theorem src_mod_algebraic_laws (x : RatQ) :
    evalLaneSrcMod .sign x ≈ RatQ.mul ratTwo (evalLaneSrcMod .bias x) ∧
    evalLaneSrcMod .comp (evalLaneSrcMod .comp x) ≈ x ∧
    evalLaneSrcMod .neg (evalLaneSrcMod .neg x) ≈ x ∧
    evalLaneSrcMod .biasNeg x = RatQ.neg (evalLaneSrcMod .bias x) ∧
    evalLaneSrcMod .signNeg x = RatQ.neg (evalLaneSrcMod .sign x) ∧
    evalLaneSrcMod .x2Neg x = RatQ.neg (evalLaneSrcMod .x2 x) ∧
    evalLaneSrcMod .absNeg x = RatQ.neg (evalLaneSrcMod .abs x) := by
  refine ⟨?_, ?_, ?_, rfl, rfl, rfl, rfl⟩
  · apply rat_eqv_of_cross
    simp only [evalLaneSrcMod, RatQ.sub, RatQ.mul, RatQ.add, RatQ.neg,
      RatQ.one, RatQ.ofInt, ratTwo, ratHalf, Int.natCast_mul]
    grind
  · apply rat_eqv_of_cross
    simp only [evalLaneSrcMod, RatQ.sub, RatQ.add, RatQ.neg, RatQ.one, RatQ.ofInt,
      Int.natCast_mul]
    grind
  · apply rat_eqv_of_cross
    simp only [evalLaneSrcMod, RatQ.neg]
    grind

/-- **R-VERIF-26.1 (2)**: `ABS` is always non-negative, `ABSNEG` is always
    non-positive, and `NOT` is an involution on `{0, 1}`. -/
theorem src_mod_abs_and_not_laws (x : RatQ) :
    RatQ.le RatQ.zero (evalLaneSrcMod .abs x) ∧
    RatQ.le (evalLaneSrcMod .absNeg x) RatQ.zero ∧
    evalLaneSrcMod .not (evalLaneSrcMod .not RatQ.zero) = RatQ.zero ∧
    evalLaneSrcMod .not (evalLaneSrcMod .not RatQ.one) = RatQ.one := by
  refine ⟨?_, ?_, rfl, rfl⟩
  · dsimp only [evalLaneSrcMod, ratAbs, RatQ.le, RatQ.zero, RatQ.ofInt]
    split
    · simp only [RatQ.neg]; omega
    · omega
  · dsimp only [evalLaneSrcMod, ratAbs, RatQ.le, RatQ.zero, RatQ.ofInt]
    split
    · simp only [RatQ.neg]; omega
    · simp only [RatQ.neg]; omega

-- ============================================================================
-- `ps_1_x` 4-Bit Result Shift Scale Table (`Fin 16`, `R-VERIF-26.2`)
-- ============================================================================

/-- Exact rational scale factor for `ps_1_x` `(dstToken >> 24) & 0xf` shift code:
    `1 -> 2`, `2 -> 4`, `3 -> 8`, `13 -> 1/8`, `14 -> 1/4`, `15 -> 1/2`, else `1`. -/
def ps1ResultShiftScale (code : Nat) : RatQ :=
  match code with
  | 1  => RatQ.ofInt 2
  | 2  => RatQ.ofInt 4
  | 3  => RatQ.ofInt 8
  | 13 => ⟨1, 8, by decide⟩
  | 14 => ⟨1, 4, by decide⟩
  | 15 => ⟨1, 2, by decide⟩
  | _  => RatQ.one

/-- **R-VERIF-26.2**: Every `ps_1_x` shift scale is strictly positive and
    `x2`/`d2`, `x4`/`d4`, `x8`/`d8` are exact multiplicative inverses. -/
theorem ps1_result_shift_positive_and_inverse :
    (∀ c : Fin 16, (ps1ResultShiftScale c.val).num > 0) ∧
    RatQ.mul (ps1ResultShiftScale 1) (ps1ResultShiftScale 15) ≈ RatQ.one ∧
    RatQ.mul (ps1ResultShiftScale 2) (ps1ResultShiftScale 14) ≈ RatQ.one ∧
    RatQ.mul (ps1ResultShiftScale 3) (ps1ResultShiftScale 13) ≈ RatQ.one := by
  refine ⟨by decide, rfl, rfl, rfl⟩

-- ============================================================================
-- `TEXKILL` Version-Aware Component Mask (`R-VERIF-26.3`)
-- ============================================================================

/-- Effective component mask tested by `kD3DSIO_TEXKILL`:
    - SM 1.x (`major < 2`): strictly `.xyz` (`mask &&& 0x7`), NEVER `.w`.
    - SM 2.0+ (`major ≥ 2`): respects the 4-bit write mask (`mask &&& 0xf`). -/
def effectiveTexkillMask (major rawWriteMask : Nat) : Nat :=
  rawWriteMask &&& (if major < 2 then 0x7 else 0xf)

theorem texkill_sm1_ignores_w_and_sm2_preserves_mask (m : Fin 16) :
    ((effectiveTexkillMask 1 m.val &&& 0x8) == 0) ∧
    effectiveTexkillMask 2 m.val = m.val ∧
    effectiveTexkillMask 3 m.val = m.val := by
  revert m; decide

-- ============================================================================
-- `LIT` Specular Gating Soundness (`R-VERIF-26.4`)
-- ============================================================================

/-- Independent D3D9 `lit - vs` specular-active predicate:
    `dst.z = pow(src.y, clamp(src.w, -128, 128))` iff BOTH `src.x > 0` AND
    `src.y > 0`, otherwise `0.0`. Requiring `src.y > 0` guarantees `pow`'s base
    is strictly positive, eliminating `pow(0, ≤0)` NaN/Inf artifacts. -/
def semD3d9LitSpecularActive (sx sy : RatQ) : Bool :=
  RatQ.lt RatQ.zero sx && RatQ.lt RatQ.zero sy

theorem lit_specular_guarantees_positive_pow_base (sx sy : RatQ)
    (h : semD3d9LitSpecularActive sx sy = true) :
    RatQ.lt RatQ.zero sx ∧ RatQ.lt RatQ.zero sy := by
  unfold semD3d9LitSpecularActive at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  exact h

/-- Negative control refuting the pre-fix `dxmt9_shader_ssa_lower.cpp:1332` `LIT`
    check (`sx > 0` alone): at `sx = 1, sy = 0`, `sx > 0` activates `pow(0, sw)`
    (NaN/Inf for `sw ≤ 0`), whereas D3D9 `semD3d9LitSpecularActive` is `false`. -/
theorem buggy_lit_only_sx_activates_zero_base :
    let sx := RatQ.one
    let sy := RatQ.zero
    (RatQ.lt RatQ.zero sx) ∧ semD3d9LitSpecularActive sx sy = false := by
  decide

end Dxmt9Semantics.D3dbc
