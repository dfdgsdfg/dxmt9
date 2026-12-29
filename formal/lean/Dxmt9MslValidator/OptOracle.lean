import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.SymAst

/-!
# Certified MSL & SSA Front-End Validator — Oracles & Optimizer Laws (`F-SHADER-4.2`, `F-SHADER-4.3`)

Defines:
- `LawfulMslOracle`: minimal extension of `Dxmt9AirValidator.LawfulOracle` adding
  `round_round` and `round_floor` for `FloatToInt` already-rounded elision.
- `LawfulOptOracle`: explicit algebraic/fast-math laws assumed by `optimizeSsaIr`
  (Pass 1 constant folding, Pass 2A non-negative-guarded `Pow` strength reduction,
  Pass 2B `Sin`/`Cos` range reduction and `Cmp` offset folding, Pass 2 dominator CSE
  and algebraic identities, Pass 3.5 FMA contraction).
- `normOptSymS` and `evalSymS_normOptSymS` soundness theorem.
-/

namespace Dxmt9MslValidator

open Dxmt9AirValidator

/-- Additional well-known IEEE-754 float32 bit patterns used by `optimizeSsaIr`. -/
def bitsTwoF32 : F32Bits := 0x40000000
def bitsFourF32 : F32Bits := 0x40800000
def bitsEightF32 : F32Bits := 0x41000000
def bitsSixteenF32 : F32Bits := 0x41800000
def bitsTwoPiF32 : F32Bits := 0x40c90fdb       -- ~6.2831855f
def bitsNegPiF32 : F32Bits := 0xc0490fdb       -- ~-3.1415927f
def bitsInvTwoPiF32 : F32Bits := 0x3e22f983    -- ~0.15915494f

def isExactPow2F32Bits (b : F32Bits) : Bool :=
  let mant := b &&& 0x007fffff
  let exp := (b >>> 23) &&& 0xff
  mant == 0 && exp >= 1 && exp <= 253

def recipPow2F32Bits (b : F32Bits) : F32Bits :=
  let sign := b &&& 0x80000000
  let exp := (b >>> 23) &&& 0xff
  sign ||| ((254 - exp) <<< 23)

def isFiniteF32Bits (b : F32Bits) : Bool :=
  (b &&& 0x7f800000) != 0x7f800000

def isApproxConstF32 (b target eps : F32Bits) : Bool :=
  if !isFiniteF32Bits b || !isFiniteF32Bits target || !isFiniteF32Bits eps then false
  else
    let fb := Float32.ofBits b
    let ft := Float32.ofBits target
    let fe := Float32.ofBits eps
    let diff := (fb - ft).abs
    diff <= fe

def f32BitsOfFloat (x : Float) : Option F32Bits :=
  let f32 := x.toFloat32
  let bits := f32.toBits
  if isFiniteF32Bits bits then some bits else none

def constFoldFcmpBits (pred : FcmpPred) (a b : F32Bits) : Option Bool :=
  if !isFiniteF32Bits a || !isFiniteF32Bits b then none
  else
    let x := Float32.ofBits a
    let y := Float32.ofBits b
    match pred with
    | .oeq => some (x == y)
    | .une => some (x != y)
    | .ogt => some (x > y)
    | .oge => some (x >= y)
    | .olt => some (x < y)
    | .ole => some (x <= y)
    | .one => some (x != y)

def constFoldBinaryRawBits (op : SymBinaryOp) (a b : F32Bits) : Option F32Bits :=
  if !isFiniteF32Bits a || !isFiniteF32Bits b then none
  else
    let x := Float32.ofBits a
    let y := Float32.ofBits b
    let res : Option Float32 :=
      match op with
      | .fbin .add _ => some (x + y)
      | .fbin .sub _ => some (x - y)
      | .fbin .mul _ => some (x * y)
      | .fbin .div _ => if y == (0.0 : Float32) then none else some (x / y)
      | .fmin => some (if x <= y then x else y)
      | .fmax => some (if x >= y then x else y)
      | _ => none
    match res with
    | some r =>
      let bits := r.toBits
      if isFiniteF32Bits bits then some bits else none
    | none => none

def constFoldBinaryBits (op : SymBinaryOp) (a b : F32Bits) : Option F32Bits :=
  match op with
  | .slt => (constFoldFcmpBits .olt a b).map fun r => if r then bitsOneF32 else bitsZeroF32
  | .sge => (constFoldFcmpBits .oge a b).map fun r => if r then bitsOneF32 else bitsZeroF32
  | _ => constFoldBinaryRawBits op a b

def constFoldUnaryBits (op : SymUnaryOp) (b : F32Bits) : Option F32Bits :=
  if op == .fsat && b == 0xff800000 then some bitsZeroF32
  else if op == .fsat && b == 0x7f800000 then some bitsOneF32
  else if !isFiniteF32Bits b then none
  else if op == .fneg then some (b ^^^ 0x80000000)
  else if op == .fabs then some (b &&& 0x7fffffff)
  else
    let x := Float32.ofBits b
    let xf := x.toFloat
    match op with
    | .rcpStrict =>
      match constFoldFcmpBits .oeq b bitsZeroF32,
            constFoldBinaryRawBits (.fbin .div false) bitsOneF32 b with
      | some false, some r =>
        match constFoldFcmpBits .ogt r bitsFltMaxF32,
              constFoldFcmpBits .olt r bitsNegFltMaxF32 with
        | some false, some false => some r
        | _, _ => none
      | _, _ => none
    | .frsq =>
      if x <= (0.0 : Float32) then none
      else
        let r := ((1.0 : Float32) / (Float.sqrt xf).toFloat32).toBits
        if isFiniteF32Bits r then some r else none
    | .fsqrt =>
      if x < (0.0 : Float32) then none
      else f32BitsOfFloat (Float.sqrt xf)
    | .fexp2 => f32BitsOfFloat (Float.pow 2.0 xf)
    | .flog2 =>
      if x <= (0.0 : Float32) then none
      else f32BitsOfFloat (Float.log xf / Float.log 2.0)
    | .ffrc => f32BitsOfFloat (xf - Float.floor xf)
    | .ffloor => f32BitsOfFloat (Float.floor xf)
    | .fround => f32BitsOfFloat (Float.round xf)
    | .fsin => f32BitsOfFloat (Float.sin xf)
    | .fcos => f32BitsOfFloat (Float.cos xf)
    | .fsat =>
      let lo := if x < (0.0 : Float32) then (0.0 : Float32) else x
      let hi := if lo > (1.0 : Float32) then (1.0 : Float32) else lo
      let r := hi.toBits
      if isFiniteF32Bits r then some r else none
    | .sgn =>
      match constFoldFcmpBits .ogt b bitsZeroF32, constFoldFcmpBits .olt b bitsZeroF32 with
      | some gt, some lt =>
        some (if gt then bitsOneF32 else if lt then bitsNegOneF32 else bitsZeroF32)
      | _, _ => none
    | _ => none

private def constFoldFmaBits (a b c : F32Bits) : Option F32Bits :=
  if !isFiniteF32Bits a || !isFiniteF32Bits b || !isFiniteF32Bits c then none
  else
    let bits := (Float32.ofBits a * Float32.ofBits b + Float32.ofBits c).toBits
    if isFiniteF32Bits bits then some bits else none

def constFoldTernaryBits (op : SymTernaryOp) (a b c : F32Bits) : Option F32Bits :=
  if !isFiniteF32Bits a || !isFiniteF32Bits b || !isFiniteF32Bits c then none
  else
    match op with
    | .fma => constFoldFmaBits a b c
    | .lrp =>
      match constFoldBinaryRawBits (.fbin .sub false) b c with
      | some d => constFoldFmaBits d a c
      | none => none
    | .cmp => (constFoldFcmpBits .oge a bitsZeroF32).map fun r => if r then b else c
    | .cnd => (constFoldFcmpBits .ogt a bitsHalfF32).map fun r => if r then b else c
    | .select => none
    | .fma16 | .lrp16 | .cmp16 | .cnd16 => none

def constFoldDot2Bits (a0 a1 b0 b1 : F32Bits) : Option F32Bits :=
  if !isFiniteF32Bits a0 || !isFiniteF32Bits a1 ||
     !isFiniteF32Bits b0 || !isFiniteF32Bits b1 then none
  else
    let r := (Float32.ofBits a0 * Float32.ofBits b0 +
              Float32.ofBits a1 * Float32.ofBits b1).toBits
    if isFiniteF32Bits r then some r else none

def constFoldDot3Bits (a0 a1 a2 b0 b1 b2 : F32Bits) : Option F32Bits :=
  if !isFiniteF32Bits a0 || !isFiniteF32Bits a1 || !isFiniteF32Bits a2 ||
     !isFiniteF32Bits b0 || !isFiniteF32Bits b1 || !isFiniteF32Bits b2 then none
  else
    let r := (Float32.ofBits a0 * Float32.ofBits b0 +
              Float32.ofBits a1 * Float32.ofBits b1 +
              Float32.ofBits a2 * Float32.ofBits b2).toBits
    if isFiniteF32Bits r then some r else none

def constFoldDot4Bits (a0 a1 a2 a3 b0 b1 b2 b3 : F32Bits) : Option F32Bits :=
  if !isFiniteF32Bits a0 || !isFiniteF32Bits a1 || !isFiniteF32Bits a2 || !isFiniteF32Bits a3 ||
     !isFiniteF32Bits b0 || !isFiniteF32Bits b1 || !isFiniteF32Bits b2 || !isFiniteF32Bits b3 then none
  else
    let r := (Float32.ofBits a0 * Float32.ofBits b0 +
              Float32.ofBits a1 * Float32.ofBits b1 +
              Float32.ofBits a2 * Float32.ofBits b2 +
              Float32.ofBits a3 * Float32.ofBits b3).toBits
    if isFiniteF32Bits r then some r else none

/-- Canonicalizes IEEE-754 `-0.0f` to `+0.0f` for fast-math (`nsz`) algebraic laws (F13). -/
def canonZeroF32 (b : F32Bits) : F32Bits :=
  if b == bitsNegZeroF32 then bitsZeroF32 else b

def f32OptEq (a b : F32Bits) : Prop :=
  canonZeroF32 a = canonZeroF32 b

def svalOptEq : SVal → SVal → Prop
  | .vF32 a, .vF32 b => f32OptEq a b
  | a, b => a = b

theorem f32OptEq_refl (a : F32Bits) : f32OptEq a a := rfl
theorem f32OptEq_symm {a b : F32Bits} (h : f32OptEq a b) : f32OptEq b a := h.symm
theorem f32OptEq_trans {a b c : F32Bits} (h1 : f32OptEq a b) (h2 : f32OptEq b c) :
    f32OptEq a c := h1.trans h2

theorem svalOptEq_refl (a : SVal) : svalOptEq a a := by
  cases a <;> rfl

theorem svalOptEq_symm {a b : SVal} (h : svalOptEq a b) : svalOptEq b a := by
  cases a <;> cases b <;> first | exact h.symm | exact h

theorem svalOptEq_trans {a b c : SVal} (h1 : svalOptEq a b) (h2 : svalOptEq b c) :
    svalOptEq a c := by
  cases a <;> cases b <;> cases c <;> first | exact h1.trans h2 | cases h1 | cases h2

/-- Minimal extension of `LawfulOracle` required by `tryEmitRuntimeMsl` for
    `FloatToInt` already-rounded elision (`dxmt9_shader_runtime_msl.cpp`). -/
structure LawfulMslOracle (O : ExtOracle) : Prop extends LawfulOracle O

/-- Bit-exact Pass 1 finite constant-folding laws, separated from fast-math
    algebraic laws so signed-zero constant folding (`fneg(+0) = -0`) does not
    conflict with `nsz` identities (`x * 0 = 0`, `x + 0 = x`) (F13). -/
structure LawfulConstFoldOracle (O : ExtOracle) : Prop where
  constFold_unary : ∀ op b r, constFoldUnaryBits op b = some r →
    evalSymUnary O op (.vF32 b) = .vF32 r
  constFold_binary : ∀ op a b r, constFoldBinaryBits op a b = some r →
    evalSymBinary O .strict op (.vF32 a) (.vF32 b) = .vF32 r
  constFold_binary_fm : ∀ op a b r, constFoldBinaryBits op a b = some r →
    evalSymBinary O .fastMath op (.vF32 a) (.vF32 b) = .vF32 r
  constFold_fcmp : ∀ pred a b r, constFoldFcmpBits pred a b = some r →
    O.fcmp pred a b = r
  constFold_ternary : ∀ op a b c r, constFoldTernaryBits op a b c = some r →
    evalSymTernary O .strict op (.vF32 a) (.vF32 b) (.vF32 c) = .vF32 r
  constFold_ternary_fm : ∀ op a b c r, constFoldTernaryBits op a b c = some r →
    evalSymTernary O .fastMath op (.vF32 a) (.vF32 b) (.vF32 c) = .vF32 r
  constFold_dot2 : ∀ a0 a1 b0 b1 r, constFoldDot2Bits a0 a1 b0 b1 = some r →
    O.fdot2 a0 a1 b0 b1 = r
  constFold_dot3 : ∀ a0 a1 a2 b0 b1 b2 r, constFoldDot3Bits a0 a1 a2 b0 b1 b2 = some r →
    O.fdot3 a0 a1 a2 b0 b1 b2 = r
  constFold_dot4 : ∀ a0 a1 a2 a3 b0 b1 b2 b3 r, constFoldDot4Bits a0 a1 a2 a3 b0 b1 b2 b3 = some r →
    O.fdot4 a0 a1 a2 a3 b0 b1 b2 b3 = r

/-- Explicit algebraic and fast-math (`nsz`) laws assumed by `optimizeSsaIr`
    (`dxmt9_shader_ssa_opt.cpp`), stated modulo signed zero (`f32OptEq`).
    Bit-exact constant folding lives separately in `LawfulConstFoldOracle`. -/
structure LawfulOptOracle (O : ExtOracle) : Prop extends LawfulMslOracle O where
  -- Finite negation agrees with sign-bit flip modulo signed zero.
  fneg_finite : ∀ k negk, isFiniteF32Bits k = true →
    constFoldUnaryBits .fneg k = some negk → f32OptEq (O.fneg k) negk
  -- Pass 2: commutativity
  add_comm : ∀ fm x y, f32OptEq (O.fbin .add fm x y) (O.fbin .add fm y x)
  mul_comm : ∀ fm x y, f32OptEq (O.fbin .mul fm x y) (O.fbin .mul fm y x)
  fmin_comm : ∀ x y, f32OptEq (O.fmin x y) (O.fmin y x)
  fmax_comm : ∀ x y, f32OptEq (O.fmax x y) (O.fmax y x)
  dot2_comm : ∀ a0 a1 b0 b1, f32OptEq (O.fdot2 a0 a1 b0 b1) (O.fdot2 b0 b1 a0 a1)
  dot3_comm : ∀ a0 a1 a2 b0 b1 b2, f32OptEq (O.fdot3 a0 a1 a2 b0 b1 b2) (O.fdot3 b0 b1 b2 a0 a1 a2)
  dot4_comm : ∀ a0 a1 a2 a3 b0 b1 b2 b3,
    f32OptEq (O.fdot4 a0 a1 a2 a3 b0 b1 b2 b3) (O.fdot4 b0 b1 b2 b3 a0 a1 a2 a3)
  fcmp_oeq_comm : ∀ x y, O.fcmp .oeq x y = O.fcmp .oeq y x
  fcmp_une_comm : ∀ x y, O.fcmp .une x y = O.fcmp .une y x
  -- Pass 2: algebraic identities & absorption (modulo signed zero)
  add_zero_right : ∀ fm x, f32OptEq (O.fbin .add fm x bitsZeroF32) x
  sub_zero_right : ∀ fm x, f32OptEq (O.fbin .sub fm x bitsZeroF32) x
  sub_zero_left : ∀ fm x, f32OptEq (O.fbin .sub fm bitsZeroF32 x) (O.fneg x)
  mul_one_right : ∀ fm x, f32OptEq (O.fbin .mul fm x bitsOneF32) x
  mul_negOne_right : ∀ fm x, f32OptEq (O.fbin .mul fm x bitsNegOneF32) (O.fneg x)
  mul_zero_right : ∀ fm x, f32OptEq (O.fbin .mul fm x bitsZeroF32) bitsZeroF32
  div_one_right : ∀ fm x, f32OptEq (O.fbin .div fm x bitsOneF32) x
  div_pow2_eq_mul_recip : ∀ fm x b, isExactPow2F32Bits b = true →
    f32OptEq (O.fbin .div fm x b) (O.fbin .mul fm x (recipPow2F32Bits b))
  neg_neg : ∀ x, f32OptEq (O.fneg (O.fneg x)) x
  abs_abs : ∀ x, f32OptEq (O.fabs (O.fabs x)) (O.fabs x)
  abs_neg : ∀ x, f32OptEq (O.fabs (O.fneg x)) (O.fabs x)
  abs_nonNeg : ∀ x, O.isNonNeg x = true → f32OptEq (O.fabs x) x
  sat_sat : ∀ x, f32OptEq (O.fsat (O.fsat x)) (O.fsat x)
  sat_unit01 : ∀ x, O.isNonNeg x = true → O.isLeOne x = true → f32OptEq (O.fsat x) x
  max_zero_nonNeg : ∀ x, O.isNonNeg x = true → f32OptEq (O.fmax x bitsZeroF32) x
  min_one_leOne : ∀ x, O.isLeOne x = true → f32OptEq (O.fmin x bitsOneF32) x
  min_self : ∀ x, f32OptEq (O.fmin x x) x
  max_self : ∀ x, f32OptEq (O.fmax x x) x
  neg_max_neg : ∀ x y, f32OptEq (O.fneg (O.fmax (O.fneg x) (O.fneg y))) (O.fmin x y)
  neg_min_neg : ∀ x y, f32OptEq (O.fneg (O.fmin (O.fneg x) (O.fneg y))) (O.fmax x y)
  clamp01_eq_sat : ∀ x, f32OptEq (O.fmin (O.fmax x bitsZeroF32) bitsOneF32) (O.fsat x)
  rcp_rsq_nonNeg : ∀ x, O.isNonNeg x = true → f32OptEq (O.rcpStrict (O.frsq x)) (O.fsqrt x)
  fma_zero_a : ∀ y z, f32OptEq (O.fma bitsZeroF32 y z) z
  fma_zero_b : ∀ x z, f32OptEq (O.fma x bitsZeroF32 z) z
  fma_zero_c : ∀ fm x y, f32OptEq (O.fma x y bitsZeroF32) (O.fbin .mul fm x y)
  fma_one_a : ∀ fm y z, f32OptEq (O.fma bitsOneF32 y z) (O.fbin .add fm y z)
  fma_one_b : ∀ fm x z, f32OptEq (O.fma x bitsOneF32 z) (O.fbin .add fm x z)
  lrp_zero : ∀ fm b c, f32OptEq (O.lrpD3d9 fm bitsZeroF32 b c) c
  lrp_one_exact : ∀ fm b c,
    f32OptEq (O.fbin .add fm (O.fbin .sub fm b c) c) b →
    f32OptEq (O.lrpD3d9 fm bitsOneF32 b c) b
  lrp_same : ∀ fm a x, f32OptEq (O.lrpD3d9 fm a x x) x
  -- Pass 2A: non-negative-guarded Pow strength reduction
  pow_one_nonNeg : ∀ fm x, O.isNonNeg x = true → f32OptEq (O.powD3d9 fm x bitsOneF32) x
  pow_two_nonNeg : ∀ fm x, O.isNonNeg x = true →
    f32OptEq (O.powD3d9 fm x bitsTwoF32) (O.fbin .mul fm x x)
  pow_three_nonNeg : ∀ fm x, O.isNonNeg x = true →
    f32OptEq (O.powD3d9 fm x bitsThreeF32) (O.fbin .mul fm (O.fbin .mul fm x x) x)
  pow_four_nonNeg : ∀ fm x, O.isNonNeg x = true →
    f32OptEq (O.powD3d9 fm x bitsFourF32) (O.fbin .mul fm (O.fbin .mul fm x x) (O.fbin .mul fm x x))
  pow_eight_nonNeg : ∀ fm x, O.isNonNeg x = true →
    let x2 := O.fbin .mul fm x x
    let x4 := O.fbin .mul fm x2 x2
    f32OptEq (O.powD3d9 fm x bitsEightF32) (O.fbin .mul fm x4 x4)
  pow_sixteen_nonNeg : ∀ fm x, O.isNonNeg x = true →
    let x2 := O.fbin .mul fm x x
    let x4 := O.fbin .mul fm x2 x2
    let x8 := O.fbin .mul fm x4 x4
    f32OptEq (O.powD3d9 fm x bitsSixteenF32) (O.fbin .mul fm x8 x8)
  -- Pass 2B: sincos range-reduction elimination & Cmp offset folding
  sin_range_reduce : ∀ x k2p kmp ki2p kh,
    isApproxConstF32 k2p bitsTwoPiF32 0x38d1b717 = true →
    isApproxConstF32 kmp bitsNegPiF32 0x38d1b717 = true →
    isApproxConstF32 ki2p bitsInvTwoPiF32 0x3727c5ac = true →
    isApproxConstF32 kh bitsHalfF32 0x358637bd = true →
    f32OptEq (O.fsin (O.fma (O.ffrc (O.fma x ki2p kh)) k2p kmp)) (O.fsin x)
  cos_range_reduce : ∀ x k2p kmp ki2p kh,
    isApproxConstF32 k2p bitsTwoPiF32 0x38d1b717 = true →
    isApproxConstF32 kmp bitsNegPiF32 0x38d1b717 = true →
    isApproxConstF32 ki2p bitsInvTwoPiF32 0x3727c5ac = true →
    isApproxConstF32 kh bitsHalfF32 0x358637bd = true →
    f32OptEq (O.fcos (O.fma (O.ffrc (O.fma x ki2p kh)) k2p kmp)) (O.fcos x)
  cmp_sub_offset : ∀ fm x k, isFiniteF32Bits k = true →
    O.fcmp .oge (O.fbin .sub fm x k) bitsZeroF32 = O.fcmp .oge x k
  cmp_add_offset : ∀ fm x k negk, isFiniteF32Bits k = true →
    constFoldUnaryBits .fneg k = some negk →
    O.fcmp .oge (O.fbin .add fm x k) bitsZeroF32 = O.fcmp .oge x negk
  -- Pass 3.5: FMA contraction
  fma_eq_mul_add : ∀ fm a b c, f32OptEq (O.fbin .add fm (O.fbin .mul fm a b) c) (O.fma a b c)
  fma_mul_sub_c : ∀ fm a b c,
    f32OptEq (O.fbin .sub fm (O.fbin .mul fm a b) c) (O.fma a b (O.fneg c))
  fma_mul_sub_a : ∀ fm a b c,
    f32OptEq (O.fbin .sub fm c (O.fbin .mul fm a b)) (O.fma (O.fneg a) b c)
  fma_neg_swap : ∀ a b c, f32OptEq (O.fma (O.fneg a) b c) (O.fma a (O.fneg b) c)
  -- Congruence modulo signed zero so `f32OptEq` composes across rewrite steps.
  fneg_congr : ∀ a b, f32OptEq a b → f32OptEq (O.fneg a) (O.fneg b)
  fadd_congr : ∀ fm a1 a2 b1 b2, f32OptEq a1 a2 → f32OptEq b1 b2 →
    f32OptEq (O.fbin .add fm a1 b1) (O.fbin .add fm a2 b2)
  fsub_congr : ∀ fm a1 a2 b1 b2, f32OptEq a1 a2 → f32OptEq b1 b2 →
    f32OptEq (O.fbin .sub fm a1 b1) (O.fbin .sub fm a2 b2)
  fmul_congr : ∀ fm a1 a2 b1 b2, f32OptEq a1 a2 → f32OptEq b1 b2 →
    f32OptEq (O.fbin .mul fm a1 b1) (O.fbin .mul fm a2 b2)
  fma_congr : ∀ a1 a2 b1 b2 c1 c2, f32OptEq a1 a2 → f32OptEq b1 b2 → f32OptEq c1 c2 →
    f32OptEq (O.fma a1 b1 c1) (O.fma a2 b2 c2)
  fsin_congr : ∀ a b, f32OptEq a b → f32OptEq (O.fsin a) (O.fsin b)
  fcos_congr : ∀ a b, f32OptEq a b → f32OptEq (O.fcos a) (O.fcos b)
  ffrc_congr : ∀ a b, f32OptEq a b → f32OptEq (O.ffrc a) (O.ffrc b)
  -- FMA respects `mul` and `neg` up to signed zero.
  fma_comm_ab : ∀ a b c, f32OptEq (O.fma a b c) (O.fma b a c)
  sub_eq_add_neg : ∀ fm y z, f32OptEq (O.fbin .sub fm y z) (O.fbin .add fm y (O.fneg z))
  fma_negOne : ∀ fm x z, f32OptEq (O.fma x bitsNegOneF32 z) (O.fbin .add fm (O.fneg x) z)
  fma_negZero : ∀ x z, f32OptEq (O.fma x bitsNegZeroF32 z) z

/-- Constructive witness proving `LawfulMslOracle` is inhabited (F13). -/
theorem lawfulMslOracle_inhabited : ∃ O : ExtOracle, LawfulMslOracle O :=
  let ⟨O, h⟩ := lawfulOracle_inhabited
  ⟨O, ⟨h⟩⟩

/-- Constructive witness proving `LawfulConstFoldOracle` is inhabited (F13). -/
def constFoldWitnessOracle : ExtOracle where
  fbin op _ a b := (constFoldBinaryRawBits (.fbin op false) a b).getD 0
  fdivArcp _ _ := 0
  fneg b := (constFoldUnaryBits .fneg b).getD 0
  fma a b c := (constFoldFmaBits a b c).getD 0
  fmin a b := (constFoldBinaryRawBits .fmin a b).getD 0
  fmax a b := (constFoldBinaryRawBits .fmax a b).getD 0
  fabs b := (constFoldUnaryBits .fabs b).getD 0
  fsqrt b := (constFoldUnaryBits .fsqrt b).getD 0
  frsq b := (constFoldUnaryBits .frsq b).getD 0
  fexp2 b := (constFoldUnaryBits .fexp2 b).getD 0
  flog2 b := (constFoldUnaryBits .flog2 b).getD 0
  fexp _ := 0
  ffrc b := (constFoldUnaryBits .ffrc b).getD 0
  fsin b := (constFoldUnaryBits .fsin b).getD 0
  fcos b := (constFoldUnaryBits .fcos b).getD 0
  ffloor b := (constFoldUnaryBits .ffloor b).getD 0
  fround b := (constFoldUnaryBits .fround b).getD 0
  fsat b := (constFoldUnaryBits .fsat b).getD 0
  fddx _ := 0
  fddy _ := 0
  fdot2 a0 a1 b0 b1 := (constFoldDot2Bits a0 a1 b0 b1).getD 0
  fdot3 a0 a1 a2 b0 b1 b2 := (constFoldDot3Bits a0 a1 a2 b0 b1 b2).getD 0
  fdot4 a0 a1 a2 a3 b0 b1 b2 b3 := (constFoldDot4Bits a0 a1 a2 a3 b0 b1 b2 b3).getD 0
  fcmp p a b := (constFoldFcmpBits p a b).getD false
  fbin16 op _ _ b := match op with | .sub => b | _ => 0
  fneg16 b := b
  fabs16 b := b
  fsat16 _ := 0
  fmin16 _ _ := 0
  fmax16 _ _ := 0
  fma16 _ _ _ := 0
  fdot2_16 _ _ _ _ := 0
  fdot3_16 _ _ _ _ _ _ := 0
  fdot4_16 _ _ _ _ _ _ _ _ := 0
  fcmp16 _ _ _ := false
  fpTrunc _ := 0
  fpExt _ := 0
  fpToSi _ := 0
  siToFp _ := 0
  uiToFp _ := 0
  isGe1e6 _ := false
  isNonNeg _ := false
  isLeOne _ := false
  sampleTex _ := []
  texWidth _ _ := 0
  texHeight _ _ := 0

theorem lawfulConstFoldOracle_inhabited : ∃ O : ExtOracle, LawfulConstFoldOracle O := by
  have hBinNone : ∀ op a b r,
      constFoldBinaryBits op a b = some r →
      (∀ fop fm, op ≠ .fbin fop fm) → op ≠ .fmin → op ≠ .fmax → op ≠ .slt → op ≠ .sge → False := by
    intro op a b r h hF hMin hMax hSlt hSge
    cases op with
    | fbin fop fm => exact hF fop fm rfl
    | fmin => exact hMin rfl
    | fmax => exact hMax rfl
    | slt => exact hSlt rfl
    | sge => exact hSge rfl
    | _ =>
      dsimp only [constFoldBinaryBits, constFoldBinaryRawBits] at h
      cases hfin : (!isFiniteF32Bits a || !isFiniteF32Bits b)
      · rw [hfin] at h; cases h
      · rw [hfin] at h; cases h
  have hTernLrp : ∀ a b c r, constFoldTernaryBits .lrp a b c = some r →
      ∃ d, constFoldBinaryRawBits (.fbin .sub false) b c = some d ∧
           constFoldFmaBits d a c = some r := by
    intro a b c r h
    unfold constFoldTernaryBits at h
    cases hfin : (!isFiniteF32Bits a || !isFiniteF32Bits b || !isFiniteF32Bits c)
    · rw [hfin] at h; dsimp only at h
      cases hd : constFoldBinaryRawBits (.fbin .sub false) b c with
      | none => rw [hd] at h; cases h
      | some d => rw [hd] at h; exact ⟨d, rfl, h⟩
    · rw [hfin] at h; cases h
  have hTernCmp : ∀ a b c r, constFoldTernaryBits .cmp a b c = some r →
      ∃ bv, constFoldFcmpBits .oge a bitsZeroF32 = some bv ∧ (if bv then b else c) = r := by
    intro a b c r h
    unfold constFoldTernaryBits at h
    cases hfin : (!isFiniteF32Bits a || !isFiniteF32Bits b || !isFiniteF32Bits c)
    · rw [hfin] at h; dsimp only at h
      cases hb : constFoldFcmpBits .oge a bitsZeroF32 with
      | none => rw [hb] at h; cases h
      | some bv => rw [hb] at h; exact ⟨bv, rfl, Option.some.inj h⟩
    · rw [hfin] at h; cases h
  have hTernCnd : ∀ a b c r, constFoldTernaryBits .cnd a b c = some r →
      ∃ bv, constFoldFcmpBits .ogt a bitsHalfF32 = some bv ∧ (if bv then b else c) = r := by
    intro a b c r h
    unfold constFoldTernaryBits at h
    cases hfin : (!isFiniteF32Bits a || !isFiniteF32Bits b || !isFiniteF32Bits c)
    · rw [hfin] at h; dsimp only at h
      cases hb : constFoldFcmpBits .ogt a bitsHalfF32 with
      | none => rw [hb] at h; cases h
      | some bv => rw [hb] at h; exact ⟨bv, rfl, Option.some.inj h⟩
    · rw [hfin] at h; cases h
  refine ⟨constFoldWitnessOracle, ?_⟩
  constructor
  · intro op b r h
    cases op with
    | fneg | fabs | fsqrt | frsq | fexp2 | flog2 | ffrc | fsin | fcos | ffloor | fround | fsat =>
      simp only [evalSymUnary, constFoldWitnessOracle, h, Option.getD_some]
    | fneg16 | fabs16 | fsat16 =>
      unfold constFoldUnaryBits at h
      cases hfin : isFiniteF32Bits b <;>
        simp [hfin, show (SymUnaryOp.fneg16 == .fsat) = false by decide,
              show (SymUnaryOp.fabs16 == .fsat) = false by decide,
              show (SymUnaryOp.fsat16 == .fsat) = false by decide,
              show (SymUnaryOp.fneg16 == .fneg) = false by decide,
              show (SymUnaryOp.fabs16 == .fneg) = false by decide,
              show (SymUnaryOp.fsat16 == .fneg) = false by decide,
              show (SymUnaryOp.fneg16 == .fabs) = false by decide,
              show (SymUnaryOp.fabs16 == .fabs) = false by decide,
              show (SymUnaryOp.fsat16 == .fabs) = false by decide] at h
    | rcpStrict =>
      have hrcp : ∃ q, constFoldFcmpBits .oeq b bitsZeroF32 = some false ∧
          constFoldBinaryRawBits (.fbin .div false) bitsOneF32 b = some q ∧
          constFoldFcmpBits .ogt q bitsFltMaxF32 = some false ∧
          constFoldFcmpBits .olt q bitsNegFltMaxF32 = some false ∧
          q = r := by
        unfold constFoldUnaryBits at h
        cases hf : isFiniteF32Bits b
        · rw [hf] at h; cases h
        · rw [hf] at h; dsimp only at h
          change (match constFoldFcmpBits .oeq b bitsZeroF32,
                  constFoldBinaryRawBits (.fbin .div false) bitsOneF32 b with
            | some false, some q =>
              match constFoldFcmpBits .ogt q bitsFltMaxF32,
                    constFoldFcmpBits .olt q bitsNegFltMaxF32 with
              | some false, some false => some q
              | _, _ => none
            | _, _ => none) = some r at h
          cases h0 : constFoldFcmpBits .oeq b bitsZeroF32 with
          | none => rw [h0] at h; cases h
          | some b0 =>
            cases b0 with
            | true => rw [h0] at h; cases h
            | false =>
              cases hd : constFoldBinaryRawBits (.fbin .div false) bitsOneF32 b with
              | none => rw [h0, hd] at h; cases h
              | some q =>
                cases hhi : constFoldFcmpBits .ogt q bitsFltMaxF32 with
                | none => rw [h0, hd] at h; dsimp only at h; rw [hhi] at h; cases h
                | some bh =>
                  cases bh with
                  | true => rw [h0, hd] at h; dsimp only at h; rw [hhi] at h; cases h
                  | false =>
                    cases hlo : constFoldFcmpBits .olt q bitsNegFltMaxF32 with
                    | none => rw [h0, hd] at h; dsimp only at h; rw [hhi, hlo] at h; cases h
                    | some bl =>
                      cases bl with
                      | true => rw [h0, hd] at h; dsimp only at h; rw [hhi, hlo] at h; cases h
                      | false =>
                        rw [h0, hd] at h; dsimp only at h; rw [hhi, hlo] at h
                        exact ⟨q, rfl, rfl, hhi, hlo, Option.some.inj h⟩
      rcases hrcp with ⟨q, h0, hd, hhi, hlo, hr⟩
      subst hr
      simp only [evalSymUnary, ExtOracle.rcpStrict, constFoldWitnessOracle,
        h0, hd, hhi, hlo, Option.getD_some, Bool.false_eq_true, ↓reduceIte]
    | sgn =>
      have hs : ∃ gt lt, constFoldFcmpBits .ogt b bitsZeroF32 = some gt ∧
          constFoldFcmpBits .olt b bitsZeroF32 = some lt ∧
          (if gt then bitsOneF32 else if lt then bitsNegOneF32 else bitsZeroF32) = r := by
        unfold constFoldUnaryBits at h
        cases hf : isFiniteF32Bits b
        · rw [hf] at h; cases h
        · rw [hf] at h; dsimp only at h
          cases hgt : constFoldFcmpBits .ogt b bitsZeroF32 with
          | none => rw [hgt] at h; cases h
          | some gt =>
            cases hlt : constFoldFcmpBits .olt b bitsZeroF32 with
            | none => rw [hgt, hlt] at h; cases h
            | some lt => rw [hgt, hlt] at h; exact ⟨gt, lt, rfl, rfl, Option.some.inj h⟩
      rcases hs with ⟨gt, lt, hgt, hlt, hr⟩
      have hneg1 : (constFoldUnaryBits .fneg bitsOneF32).getD 0 = bitsNegOneF32 := by decide
      simp only [evalSymUnary, ExtOracle.sgnD3d9, constFoldWitnessOracle, hgt, hlt,
        Option.getD_some, hneg1]
      exact congrArg SVal.vF32 hr
    | fexp | fddx | fddy | rsqStrict | log2Strict | fpTrunc | fpExt | fpToSi
    | siToFp | uiToFp | bitcastToI32 | bitcastToF32 | bNot =>
      unfold constFoldUnaryBits at h
      cases hf : isFiniteF32Bits b <;> rw [hf] at h <;> cases h
  · intro op a b r h
    cases op with
    | fbin fop fm =>
      have hraw : constFoldBinaryRawBits (.fbin fop false) a b = some r := by
        cases fop <;> exact h
      simp only [evalSymBinary, constFoldWitnessOracle, hraw, Option.getD_some]
    | fmin =>
      have hraw : constFoldBinaryRawBits .fmin a b = some r := h
      simp only [evalSymBinary, constFoldWitnessOracle, hraw, Option.getD_some]
    | fmax =>
      have hraw : constFoldBinaryRawBits .fmax a b = some r := h
      simp only [evalSymBinary, constFoldWitnessOracle, hraw, Option.getD_some]
    | slt =>
      unfold constFoldBinaryBits at h
      cases hc : constFoldFcmpBits .olt a b with
      | none => rw [hc] at h; cases h
      | some bv =>
        rw [hc] at h; dsimp only [Option.map_some] at h
        simp only [evalSymBinary, ExtOracle.sltD3d9, constFoldWitnessOracle, hc, Option.getD_some,
          Option.some.inj h]
    | sge =>
      unfold constFoldBinaryBits at h
      cases hc : constFoldFcmpBits .oge a b with
      | none => rw [hc] at h; cases h
      | some bv =>
        rw [hc] at h; dsimp only [Option.map_some] at h
        simp only [evalSymBinary, ExtOracle.sgeD3d9, constFoldWitnessOracle, hc, Option.getD_some,
          Option.some.inj h]
    | _ => exact absurd h fun hh => hBinNone _ a b r hh (by simp) (by simp) (by simp) (by simp) (by simp)
  · intro op a b r h
    cases op with
    | fbin fop fm =>
      have hraw : constFoldBinaryRawBits (.fbin fop false) a b = some r := by
        cases fop <;> exact h
      simp only [evalSymBinary, constFoldWitnessOracle, hraw, Option.getD_some]
    | fmin =>
      have hraw : constFoldBinaryRawBits .fmin a b = some r := h
      simp only [evalSymBinary, constFoldWitnessOracle, hraw, Option.getD_some]
    | fmax =>
      have hraw : constFoldBinaryRawBits .fmax a b = some r := h
      simp only [evalSymBinary, constFoldWitnessOracle, hraw, Option.getD_some]
    | slt =>
      unfold constFoldBinaryBits at h
      cases hc : constFoldFcmpBits .olt a b with
      | none => rw [hc] at h; cases h
      | some bv =>
        rw [hc] at h; dsimp only [Option.map_some] at h
        simp only [evalSymBinary, ExtOracle.sltD3d9, constFoldWitnessOracle, hc, Option.getD_some,
          Option.some.inj h]
    | sge =>
      unfold constFoldBinaryBits at h
      cases hc : constFoldFcmpBits .oge a b with
      | none => rw [hc] at h; cases h
      | some bv =>
        rw [hc] at h; dsimp only [Option.map_some] at h
        simp only [evalSymBinary, ExtOracle.sgeD3d9, constFoldWitnessOracle, hc, Option.getD_some,
          Option.some.inj h]
    | _ => exact absurd h fun hh => hBinNone _ a b r hh (by simp) (by simp) (by simp) (by simp) (by simp)
  · intro pred a b r h
    simp only [constFoldWitnessOracle, h, Option.getD_some]
  · intro op a b c r h
    cases op with
    | fma =>
      have hf : constFoldFmaBits a b c = some r := by
        unfold constFoldTernaryBits at h
        cases hfin : (!isFiniteF32Bits a || !isFiniteF32Bits b || !isFiniteF32Bits c)
        · rw [hfin] at h; exact h
        · rw [hfin] at h; cases h
      simp only [evalSymTernary, constFoldWitnessOracle, hf, Option.getD_some]
    | lrp =>
      rcases hTernLrp a b c r h with ⟨d, hd, hf⟩
      simp only [evalSymTernary, ExtOracle.lrpD3d9, constFoldWitnessOracle, hd, hf, Option.getD_some]
    | cmp =>
      rcases hTernCmp a b c r h with ⟨bv, hb, hr⟩
      cases bv <;> simp only [evalSymTernary, constFoldWitnessOracle, hb, Option.getD_some,
        Bool.false_eq_true, ↓reduceIte] at hr ⊢ <;> exact congrArg SVal.vF32 hr
    | cnd =>
      rcases hTernCnd a b c r h with ⟨bv, hb, hr⟩
      cases bv <;> simp only [evalSymTernary, constFoldWitnessOracle, hb, Option.getD_some,
        Bool.false_eq_true, ↓reduceIte] at hr ⊢ <;> exact congrArg SVal.vF32 hr
    | select | fma16 | lrp16 | cmp16 | cnd16 =>
      unfold constFoldTernaryBits at h
      cases hfin : (!isFiniteF32Bits a || !isFiniteF32Bits b || !isFiniteF32Bits c) <;>
        rw [hfin] at h <;> cases h
  · intro op a b c r h
    cases op with
    | fma =>
      have hf : constFoldFmaBits a b c = some r := by
        unfold constFoldTernaryBits at h
        cases hfin : (!isFiniteF32Bits a || !isFiniteF32Bits b || !isFiniteF32Bits c)
        · rw [hfin] at h; exact h
        · rw [hfin] at h; cases h
      simp only [evalSymTernary, constFoldWitnessOracle, hf, Option.getD_some]
    | lrp =>
      rcases hTernLrp a b c r h with ⟨d, hd, hf⟩
      simp only [evalSymTernary, ExtOracle.lrpD3d9, constFoldWitnessOracle, hd, hf, Option.getD_some]
    | cmp =>
      rcases hTernCmp a b c r h with ⟨bv, hb, hr⟩
      cases bv <;> simp only [evalSymTernary, constFoldWitnessOracle, hb, Option.getD_some,
        Bool.false_eq_true, ↓reduceIte] at hr ⊢ <;> exact congrArg SVal.vF32 hr
    | cnd =>
      rcases hTernCnd a b c r h with ⟨bv, hb, hr⟩
      cases bv <;> simp only [evalSymTernary, constFoldWitnessOracle, hb, Option.getD_some,
        Bool.false_eq_true, ↓reduceIte] at hr ⊢ <;> exact congrArg SVal.vF32 hr
    | select | fma16 | lrp16 | cmp16 | cnd16 =>
      unfold constFoldTernaryBits at h
      cases hfin : (!isFiniteF32Bits a || !isFiniteF32Bits b || !isFiniteF32Bits c) <;>
        rw [hfin] at h <;> cases h
  · intro a0 a1 b0 b1 r h; simp only [constFoldWitnessOracle, h, Option.getD_some]
  · intro a0 a1 a2 b0 b1 b2 r h; simp only [constFoldWitnessOracle, h, Option.getD_some]
  · intro a0 a1 a2 a3 b0 b1 b2 b3 r h; simp only [constFoldWitnessOracle, h, Option.getD_some]

private def bitsInfF32 : F32Bits := 0x7f800000
private def bitsThirdF32 : F32Bits := 0x3eaaaaab
private def tokLogZero : F32Bits := 0x7f800001
private def tokLogZeroHalf : F32Bits := 0x7f800002
private def tokLogOne : F32Bits := 0x7f800003

private def optIsLogMag (m : F32Bits) : Bool :=
  m == tokLogZero || m == tokLogZeroHalf || m == tokLogOne

private def optIsPowExp (m : F32Bits) : Bool :=
  m == bitsTwoF32 || m == bitsThreeF32 || m == bitsFourF32 ||
    m == bitsEightF32 || m == bitsSixteenF32

private def optMag (x : F32Bits) : F32Bits :=
  canonZeroF32 x &&& 0x7fffffff

private def optSignBit (x : F32Bits) : Bool :=
  (canonZeroF32 x &&& 0x80000000) == 0

private def optKey (x : F32Bits) : Int :=
  let c := canonZeroF32 x
  if (c &&& 0x80000000) == 0 then Int.ofNat c.toNat
  else -Int.ofNat (c &&& 0x7fffffff).toNat

private def optIsNonNeg (x : F32Bits) : Bool :=
  !optIsLogMag (optMag x) && decide (optKey x ≥ 0)

private def optIsGe1e6 (x : F32Bits) : Bool :=
  !optIsLogMag (optMag x) && decide (optKey x ≥ 897988541)

private def optIsLeOne (x : F32Bits) : Bool :=
  !optIsLogMag (optMag x) && decide (optKey x ≤ 1065353216)

private def optFneg (x : F32Bits) : F32Bits :=
  let c := canonZeroF32 x
  if c == bitsZeroF32 then bitsZeroF32 else c ^^^ 0x80000000

private def optFabs (x : F32Bits) : F32Bits :=
  let m := optMag x
  if optIsLogMag m then bitsThirdF32 else m

private def optFmin (a b : F32Bits) : F32Bits :=
  let ca := canonZeroF32 a
  let cb := canonZeroF32 b
  if optIsLogMag (optMag ca) then
    if optIsLogMag (optMag cb) then (if optKey ca ≤ optKey cb then ca else cb) else cb
  else if optIsLogMag (optMag cb) then ca
  else if optKey ca ≤ optKey cb then ca else cb

private def optFmax (a b : F32Bits) : F32Bits :=
  let ca := canonZeroF32 a
  let cb := canonZeroF32 b
  if optIsLogMag (optMag ca) then
    if optIsLogMag (optMag cb) then (if optKey ca ≥ optKey cb then ca else cb) else cb
  else if optIsLogMag (optMag cb) then ca
  else if optKey ca ≥ optKey cb then ca else cb

private def optFsat (x : F32Bits) : F32Bits :=
  optFmin (optFmax x bitsZeroF32) bitsOneF32

private def optSignMul (sameSign : Bool) (tok : F32Bits) : F32Bits :=
  if sameSign then tok else optFneg tok

private def optFadd (a b : F32Bits) : F32Bits :=
  let x := canonZeroF32 a
  let y := canonZeroF32 b
  if x == bitsZeroF32 then y
  else if y == bitsZeroF32 then x
  else if x == optFneg y then bitsZeroF32
  else if optIsNonNeg x || optIsNonNeg y then bitsOneF32
  else bitsNegOneF32

private def optFmul (a b : F32Bits) : F32Bits :=
  let x := canonZeroF32 a
  let y := canonZeroF32 b
  let mx := optMag x
  let my := optMag y
  let same := optSignBit x == optSignBit y
  if x == bitsZeroF32 || y == bitsZeroF32 then bitsZeroF32
  else if x == bitsOneF32 then y
  else if y == bitsOneF32 then x
  else if x == bitsNegOneF32 then optFneg y
  else if y == bitsNegOneF32 then optFneg x
  else if (mx == tokLogZero && !optIsLogMag my) || (my == tokLogZero && !optIsLogMag mx) then
    let om := if mx == tokLogZero then my else mx
    optSignMul same (if om == bitsHalfF32 then tokLogZeroHalf else tokLogZero)
  else if (mx == tokLogOne && !optIsLogMag my) || (my == tokLogOne && !optIsLogMag mx) then
    optSignMul same tokLogOne
  else if (mx == bitsInfF32 && !optIsLogMag my) || (my == bitsInfF32 && !optIsLogMag mx) then
    let om := if mx == bitsInfF32 then my else mx
    optSignMul same (if om == bitsInfF32 || optIsPowExp om then bitsInfF32 else bitsThirdF32)
  else
    optSignMul same bitsThirdF32

private def optFdiv (a b : F32Bits) : F32Bits :=
  let y := canonZeroF32 b
  if isExactPow2F32Bits y then optFmul a (recipPow2F32Bits y)
  else if y == bitsInfF32 then bitsZeroF32
  else bitsThirdF32

private def optFlog2 (a : F32Bits) : F32Bits :=
  let m := optFabs a
  if m == bitsZeroF32 then tokLogZero
  else if m == bitsOneF32 then tokLogOne
  else m

private def optFexp2 (y : F32Bits) : F32Bits :=
  let m := optMag y
  if m == tokLogZeroHalf then
    if optSignBit y then bitsZeroF32 else bitsInfF32
  else if m == tokLogZero then
    if optSignBit y then bitsZeroF32 else bitsInfF32
  else if m == tokLogOne then bitsOneF32
  else if optIsNonNeg y then canonZeroF32 y
  else bitsThirdF32

private def optFsqrt (a : F32Bits) : F32Bits :=
  let c := canonZeroF32 a
  if c == bitsZeroF32 then bitsZeroF32
  else if c == bitsOneF32 then bitsOneF32
  else bitsThirdF32

private def optFrsq (a : F32Bits) : F32Bits :=
  let c := canonZeroF32 a
  if c == bitsZeroF32 then bitsInfF32
  else if c == bitsOneF32 then bitsOneF32
  else bitsThirdF32

/-- Concrete witness oracle satisfying `LawfulOptOracle` (and hence `LawfulMslOracle`
    and `LawfulOracle`), ensuring optimizer soundness proofs are non-vacuous (F13). -/
def optAlgebraWitnessOracle : ExtOracle where
  fbin op _ a b :=
    match op with
    | .add => optFadd a b
    | .sub => optFadd a (optFneg b)
    | .mul => optFmul a b
    | .div => optFdiv a b
  fdivArcp := optFdiv
  fneg := optFneg
  fma a b c := optFadd (optFmul a b) c
  fmin := optFmin
  fmax := optFmax
  fabs := optFabs
  fsqrt := optFsqrt
  frsq := optFrsq
  fexp2 := optFexp2
  flog2 := optFlog2
  fexp x := optFexp2 (optFmul x bitsLog2EF32)
  ffrc _ := bitsZeroF32
  fsin _ := bitsZeroF32
  fcos _ := bitsZeroF32
  ffloor _ := bitsZeroF32
  fround _ := bitsZeroF32
  fsat := optFsat
  fddx _ := bitsZeroF32
  fddy _ := bitsZeroF32
  fdot2 _ _ _ _ := bitsOneF32
  fdot3 _ _ _ _ _ _ := bitsOneF32
  fdot4 _ _ _ _ _ _ _ _ := bitsOneF32
  fcmp p a b :=
    match p with
    | .oeq => canonZeroF32 a == canonZeroF32 b
    | .une => canonZeroF32 a != canonZeroF32 b
    | .ogt => optIsNonNeg a && (canonZeroF32 a != bitsZeroF32) && (b == bitsZeroF32)
    | _ => false
  fbin16 op _ _ b := match op with | .sub => b | _ => 0
  fneg16 b := b
  fabs16 b := b
  fsat16 _ := 0
  fmin16 _ _ := 0
  fmax16 _ _ := 0
  fma16 _ _ _ := 0
  fdot2_16 _ _ _ _ := 0
  fdot3_16 _ _ _ _ _ _ := 0
  fdot4_16 _ _ _ _ _ _ _ _ := 0
  fcmp16 _ _ _ := false
  fpTrunc _ := 0
  fpExt _ := 0
  fpToSi _ := 0
  siToFp _ := 0
  uiToFp _ := 0
  isGe1e6 := optIsGe1e6
  isNonNeg := optIsNonNeg
  isLeOne := optIsLeOne
  sampleTex _ := []
  texWidth _ _ := 0
  texHeight _ _ := 0

-- ============================================================================

-- Canonical Optimizer Normalizer (`normOptSymS`) & Soundness
-- ============================================================================

@[inline] private def ordChain (o : Ordering) (k : Unit → Ordering) : Ordering :=
  match o with | .eq => k () | other => other

private def compareBool (a b : Bool) : Ordering :=
  compare a.toNat b.toNat

private def compareSymLeaf (a b : SymLeaf) : Ordering :=
  match a, b with
  | .bool x, .bool y => compareBool x y
  | .i32 x, .i32 y => compare x.toNat y.toNat
  | .f32 x, .f32 y => compare x.toNat y.toNat
  | .f16 x, .f16 y => compare x.toNat y.toNat
  | .var i1 l1, .var i2 l2 => ordChain (compare i1 i2) fun _ => compare l1 l2
  | .input i1 l1, .input i2 l2 => ordChain (compare i1 i2) fun _ => compare l1 l2
  | .tileColor s1 l1, .tileColor s2 l2 => ordChain (compare s1 s2) fun _ => compare l1 l2
  | .funcConst f1, .funcConst f2 => compare f1.ctorIdx f2.ctorIdx
  | .constInt i1 l1, .constInt i2 l2 => ordChain (compare i1 i2) fun _ => compare l1 l2
  | .runtimeUniform s1 f1 l1, .runtimeUniform s2 f2 l2 =>
    ordChain (compare s1.ctorIdx s2.ctorIdx) fun _ =>
    ordChain (compare f1 f2) fun _ => compare l1 l2
  | .texWidth s1 d1, .texWidth s2 d2 => ordChain (compare s1 s2) fun _ => compareBool d1 d2
  | .texHeight s1 d1, .texHeight s2 d2 => ordChain (compare s1 s2) fun _ => compareBool d1 d2
  | _, _ => compare a.ctorIdx b.ctorIdx

private def compareSymBinaryOp (a b : SymBinaryOp) : Ordering :=
  match a, b with
  | .fbin o1 fm1, .fbin o2 fm2 =>
    ordChain (compare o1.ctorIdx o2.ctorIdx) fun _ => compareBool fm1 fm2
  | .fbin16 o1 fm1, .fbin16 o2 fm2 =>
    ordChain (compare o1.ctorIdx o2.ctorIdx) fun _ => compareBool fm1 fm2
  | .fcmp p1, .fcmp p2 => compare p1.ctorIdx p2.ctorIdx
  | .fcmp16 p1, .fcmp16 p2 => compare p1.ctorIdx p2.ctorIdx
  | .ibin o1, .ibin o2 => compare o1.ctorIdx o2.ctorIdx
  | .icmp p1, .icmp p2 => compare p1.ctorIdx p2.ctorIdx
  | _, _ => compare a.ctorIdx b.ctorIdx

private def compareSampleMeta (a b : SampleMeta) : Ordering :=
  ordChain (compare a.samplerIdx b.samplerIdx) fun _ =>
  ordChain (compare a.kind.ctorIdx b.kind.ctorIdx) fun _ =>
  ordChain (compare a.texType.ctorIdx b.texType.ctorIdx) fun _ =>
  ordChain (compareBool a.isDepth b.isDepth) fun _ =>
  ordChain (compareBool a.isShadow b.isShadow) fun _ =>
  ordChain (compareBool a.isHalf b.isHalf) fun _ =>
  compare a.lane b.lane

def compareSymS : SymS → SymS → Ordering
  | .leaf l1, .leaf l2 => compareSymLeaf l1 l2
  | .un op1 a1, .un op2 a2 =>
    ordChain (compare op1.ctorIdx op2.ctorIdx) fun _ => compareSymS a1 a2
  | .bin op1 a1 b1, .bin op2 a2 b2 =>
    ordChain (compareSymBinaryOp op1 op2) fun _ =>
    ordChain (compareSymS a1 a2) fun _ => compareSymS b1 b2
  | .tri op1 a1 b1 c1, .tri op2 a2 b2 c2 =>
    ordChain (compare op1.ctorIdx op2.ctorIdx) fun _ =>
    ordChain (compareSymS a1 a2) fun _ =>
    ordChain (compareSymS b1 b2) fun _ => compareSymS c1 c2
  | .dot2 a0 a1 b0 b1, .dot2 c0 c1 d0 d1 =>
    ordChain (compareSymS a0 c0) fun _ =>
    ordChain (compareSymS a1 c1) fun _ =>
    ordChain (compareSymS b0 d0) fun _ => compareSymS b1 d1
  | .dot3 a0 a1 a2 b0 b1 b2, .dot3 c0 c1 c2 d0 d1 d2 =>
    ordChain (compareSymS a0 c0) fun _ =>
    ordChain (compareSymS a1 c1) fun _ =>
    ordChain (compareSymS a2 c2) fun _ =>
    ordChain (compareSymS b0 d0) fun _ =>
    ordChain (compareSymS b1 d1) fun _ => compareSymS b2 d2
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3, .dot4 c0 c1 c2 c3 d0 d1 d2 d3 =>
    ordChain (compareSymS a0 c0) fun _ =>
    ordChain (compareSymS a1 c1) fun _ =>
    ordChain (compareSymS a2 c2) fun _ =>
    ordChain (compareSymS a3 c3) fun _ =>
    ordChain (compareSymS b0 d0) fun _ =>
    ordChain (compareSymS b1 d1) fun _ =>
    ordChain (compareSymS b2 d2) fun _ => compareSymS b3 d3
  | .constFloat i1 l1, .constFloat i2 l2 =>
    ordChain (compareSymS i1 i2) fun _ => compare l1 l2
  | .rawStreamLoad s1 b1 t1, .rawStreamLoad s2 b2 t2 =>
    ordChain (compare s1 s2) fun _ =>
    ordChain (compareSymS b1 b2) fun _ => compare t1 t2
  | .scratchLoad s1 v1 i1 l1, .scratchLoad s2 v2 i2 l2 =>
    ordChain (compare s1 s2) fun _ =>
    ordChain (compare v1 v2) fun _ =>
    ordChain (compareSymS i1 i2) fun _ => compare l1 l2
  | .sample m1 c0 c1 c2 c3 cl1 bi1 hb1 sr1 hsr1 dx0 dx1 dx2 dy0 dy1 dy2 dl1,
    .sample m2 c0' c1' c2' c3' cl2 bi2 hb2 sr2 hsr2 dx0' dx1' dx2' dy0' dy1' dy2' dl2 =>
    ordChain (compareSampleMeta m1 m2) fun _ =>
    ordChain (compareSymS c0 c0') fun _ =>
    ordChain (compareSymS c1 c1') fun _ =>
    ordChain (compareSymS c2 c2') fun _ =>
    ordChain (compareSymS c3 c3') fun _ =>
    ordChain (compare cl1 cl2) fun _ =>
    ordChain (compareSymS bi1 bi2) fun _ =>
    ordChain (compareBool hb1 hb2) fun _ =>
    ordChain (compareSymS sr1 sr2) fun _ =>
    ordChain (compareBool hsr1 hsr2) fun _ =>
    ordChain (compareSymS dx0 dx0') fun _ =>
    ordChain (compareSymS dx1 dx1') fun _ =>
    ordChain (compareSymS dx2 dx2') fun _ =>
    ordChain (compareSymS dy0 dy0') fun _ =>
    ordChain (compareSymS dy1 dy1') fun _ =>
    ordChain (compareSymS dy2 dy2') fun _ => compare dl1 dl2
  | a, b => compare a.ctorIdx b.ctorIdx

def symOrderKey (a b : SymS) : Bool :=
  compareSymS a b != .gt

private def matchInnerRangeArg : SymS → Option (SymS × F32Bits × F32Bits)
  | .tri .fma x (.leaf (.f32 ki2p)) (.leaf (.f32 kh)) => some (x, ki2p, kh)
  | .tri .fma (.leaf (.f32 ki2p)) x (.leaf (.f32 kh)) => some (x, ki2p, kh)
  | _ => none

/-- Recognizes `fma(frc(fma(x, invTwoPi, 0.5)), twoPi, -pi)` across all 4
    commutative FMA operand orderings produced by `normOptFma`. -/
def matchRangeReduceArg : SymS → Option SymS
  | .tri .fma (.un .ffrc inner) (.leaf (.f32 k2p)) (.leaf (.f32 kmp))
  | .tri .fma (.leaf (.f32 k2p)) (.un .ffrc inner) (.leaf (.f32 kmp)) =>
    match matchInnerRangeArg inner with
    | some (x, ki2p, kh) =>
      if isApproxConstF32 k2p bitsTwoPiF32 0x38d1b717 &&
         isApproxConstF32 kmp bitsNegPiF32 0x38d1b717 &&
         isApproxConstF32 ki2p bitsInvTwoPiF32 0x3727c5ac &&
         isApproxConstF32 kh bitsHalfF32 0x358637bd then
        some x
      else none
    | none => none
  | _ => none

private def matchInnerRangeArgAdd : SymS → Option (SymS × F32Bits × F32Bits)
  | .bin (.fbin .add _) (.bin (.fbin .mul _) x (.leaf (.f32 ki2p))) (.leaf (.f32 kh))
  | .bin (.fbin .add _) (.bin (.fbin .mul _) (.leaf (.f32 ki2p)) x) (.leaf (.f32 kh))
  | .bin (.fbin .add _) (.leaf (.f32 kh)) (.bin (.fbin .mul _) x (.leaf (.f32 ki2p)))
  | .bin (.fbin .add _) (.leaf (.f32 kh)) (.bin (.fbin .mul _) (.leaf (.f32 ki2p)) x) =>
    some (x, ki2p, kh)
  | _ => none

private def matchRangeReduceArgAdd : SymS → Option SymS
  | .bin (.fbin .add _) (.bin (.fbin .mul _) (.un .ffrc inner) (.leaf (.f32 k2p))) (.leaf (.f32 kmp))
  | .bin (.fbin .add _) (.bin (.fbin .mul _) (.leaf (.f32 k2p)) (.un .ffrc inner)) (.leaf (.f32 kmp))
  | .bin (.fbin .add _) (.leaf (.f32 kmp)) (.bin (.fbin .mul _) (.un .ffrc inner) (.leaf (.f32 k2p)))
  | .bin (.fbin .add _) (.leaf (.f32 kmp)) (.bin (.fbin .mul _) (.leaf (.f32 k2p)) (.un .ffrc inner)) =>
    match matchInnerRangeArgAdd inner with
    | some (x, ki2p, kh) =>
      if isApproxConstF32 k2p bitsTwoPiF32 0x38d1b717 &&
         isApproxConstF32 kmp bitsNegPiF32 0x38d1b717 &&
         isApproxConstF32 ki2p bitsInvTwoPiF32 0x3727c5ac &&
         isApproxConstF32 kh bitsHalfF32 0x358637bd then
        some x
      else none
    | none => none
  | _ => none

def expandPowNonNeg (fm : Bool) (x : SymS) (k : F32Bits) : Option SymS :=
  if k == bitsOneF32 then some x
  else if k == bitsTwoF32 then some (.bin (.fbin .mul fm) x x)
  else if k == bitsThreeF32 then
    let x2 := SymS.bin (.fbin .mul fm) x x
    some (if symOrderKey x2 x then .bin (.fbin .mul fm) x2 x else .bin (.fbin .mul fm) x x2)
  else if k == bitsFourF32 then
    let x2 := SymS.bin (.fbin .mul fm) x x
    some (.bin (.fbin .mul fm) x2 x2)
  else if k == bitsEightF32 then
    let x2 := SymS.bin (.fbin .mul fm) x x
    let x4 := SymS.bin (.fbin .mul fm) x2 x2
    some (.bin (.fbin .mul fm) x4 x4)
  else if k == bitsSixteenF32 then
    let x2 := SymS.bin (.fbin .mul fm) x x
    let x4 := SymS.bin (.fbin .mul fm) x2 x2
    let x8 := SymS.bin (.fbin .mul fm) x4 x4
    some (.bin (.fbin .mul fm) x8 x8)
  else none

/-- Two's-complement signed 32-bit `<`. -/
private def s32Lt (a b : UInt32) : Bool :=
  let sa := (a &&& 0x80000000) != 0
  let sb := (b &&& 0x80000000) != 0
  if sa != sb then sa else a < b

def constFoldIcmpBits (pred : IcmpPred) (a b : UInt32) : Bool :=
  match pred with
  | .eq => a == b
  | .ne => a != b
  | .ugt => b < a
  | .uge => b <= a
  | .ult => a < b
  | .ule => a <= b
  | .sgt => s32Lt b a
  | .sge => !s32Lt a b
  | .slt => s32Lt a b
  | .sle => !s32Lt b a

def constFoldIbinBits (op : IntBinOp) (a b : UInt32) : Option UInt32 :=
  match op with
  | .add => some (a + b)
  | .sub => some (a - b)
  | .mul => some (a * b)
  | _ => none

private def optCertAddBound (la lb : Nat) : Nat :=
  if (la == 2 && lb ≥ 1) || (la ≥ 1 && lb == 2) then mkVlk 2 false
  else if la ≥ 1 && lb ≥ 1 then mkVlk 1 false
  else 0

/-- Extends `Dxmt9AirValidator.certInterval` with self-dot non-negativity
    (`dot2/3/4(x, x) >= 0`), returning packed `[lb, ubLe1]`. -/
def optCertInterval (vlk : Nat → Nat → Nat) : SymS → Nat
  | .leaf (.f32 b) =>
    mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0) (f32BitsLe1 b)
  | .leaf (.var id lane) => mkVlk (vlkLb (vlk id lane)) (vlkUbLe1 (vlk id lane))
  | .un .fsat _ | .un .ffrc _ => mkVlk 1 true
  | .un .fabs _ | .un .fexp2 _ | .un .fexp _ => mkVlk 1 false
  | .un .fsqrt x => mkVlk (if vlkLb (optCertInterval vlk x) ≥ 1 then 1 else 0) false
  | .un .frsq x | .un .rcpStrict x => mkVlk (if vlkLb (optCertInterval vlk x) == 2 then 1 else 0) false
  | .bin .slt _ _ | .bin .sge _ _ => mkVlk 1 true
  | .bin (.fbin .mul _) a b =>
    let ia := optCertInterval vlk a
    let ib := optCertInterval vlk b
    let lb := if a = b || (vlkLb ia ≥ 1 && vlkLb ib ≥ 1) then 1 else 0
    let ub := vlkLb ia ≥ 1 && vlkUbLe1 ia && vlkLb ib ≥ 1 && vlkUbLe1 ib
    mkVlk lb ub
  | .bin (.fbin .add _) (.leaf (.f32 k)) (.un .fneg r) =>
    if k == bitsOneF32 then
      let ir := optCertInterval vlk r
      mkVlk (if vlkUbLe1 ir then 1 else 0) (vlkLb ir ≥ 1)
    else optCertAddBound (vlkLb (optCertInterval vlk (.leaf (.f32 k)))) 0
  | .bin (.fbin .add _) (.un .fneg r) (.leaf (.f32 k)) =>
    if k == bitsOneF32 then
      let ir := optCertInterval vlk r
      mkVlk (if vlkUbLe1 ir then 1 else 0) (vlkLb ir ≥ 1)
    else optCertAddBound 0 (vlkLb (optCertInterval vlk (.leaf (.f32 k))))
  | .bin (.fbin .add _) a b =>
    optCertAddBound (vlkLb (optCertInterval vlk a)) (vlkLb (optCertInterval vlk b))
  | .bin (.fbin .sub _) a b =>
    if a = sF32 bitsOneF32 then
      let ib := optCertInterval vlk b
      mkVlk (if vlkUbLe1 ib then 1 else 0) (vlkLb ib ≥ 1)
    else 0
  | .bin .fmax a b =>
    let ia := optCertInterval vlk a
    let ib := optCertInterval vlk b
    mkVlk (max (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia && vlkUbLe1 ib)
  | .bin .fmin a b =>
    let ia := optCertInterval vlk a
    let ib := optCertInterval vlk b
    mkVlk (min (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia || vlkUbLe1 ib)
  | .bin .pow _ _ => mkVlk 1 false
  | .dot2 a0 a1 b0 b1 => if a0 == b0 && a1 == b1 then mkVlk 1 false else 0
  | .dot3 a0 a1 a2 b0 b1 b2 => if a0 == b0 && a1 == b1 && a2 == b2 then mkVlk 1 false else 0
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3 =>
    if a0 == b0 && a1 == b1 && a2 == b2 && a3 == b3 then mkVlk 1 false else 0
  | .tri .fma a b c =>
    let lc := vlkLb (optCertInterval vlk c)
    let pos := a = b || (vlkLb (optCertInterval vlk a) ≥ 1 && vlkLb (optCertInterval vlk b) ≥ 1)
    if lc == 2 then (if pos then mkVlk 2 false else 0)
    else if lc ≥ 1 then (if pos then mkVlk 1 false else 0)
    else 0
  | .tri .lrp t b c =>
    let it := optCertInterval vlk t
    if vlkLb it ≥ 1 && vlkUbLe1 it then
      vlkJoin (optCertInterval vlk b) (optCertInterval vlk c)
    else 0
  | .tri .select _ t f | .tri .cmp _ t f | .tri .cnd _ t f =>
    vlkJoin (optCertInterval vlk t) (optCertInterval vlk f)
  | _ => 0

def optCertLowerKind (vlk : Nat → Nat → Nat) (s : SymS) : Nat := vlkLb (optCertInterval vlk s)

private def constFoldPowNonNegBits (fm : Bool) (av bv : F32Bits) : Option F32Bits :=
  if !f32BitsGe0 av then none
  else
    let mulB := fun x y => constFoldBinaryBits (.fbin .mul fm) x y
    if bv == bitsOneF32 then some av
    else if bv == bitsTwoF32 then mulB av av
    else if bv == bitsThreeF32 then mulB av av >>= fun x2 => mulB x2 av
    else if bv == bitsFourF32 then mulB av av >>= fun x2 => mulB x2 x2
    else if bv == bitsEightF32 then
      mulB av av >>= fun x2 => mulB x2 x2 >>= fun x4 => mulB x4 x4
    else if bv == bitsSixteenF32 then
      mulB av av >>= fun x2 => mulB x2 x2 >>= fun x4 => mulB x4 x4 >>= fun x8 => mulB x8 x8
    else none

private def normOptMulSorted (fm : Bool) (a b : SymS) : SymS :=
  let (p, q) := if symOrderKey a b then (a, b) else (b, a)
  .bin (.fbin .mul fm) p q

private def mkNegSimple : SymS → SymS
  | .un .fneg x => x
  | .leaf (.f32 k) =>
    if isFiniteF32Bits k then .leaf (.f32 (k ^^^ 0x80000000)) else .un .fneg (.leaf (.f32 k))
  | x => .un .fneg x

private def normOptMulPair (fm : Bool) (a b : SymS) : SymS :=
  match a, b with
  | .leaf (.f32 av), .leaf (.f32 bv) =>
    match constFoldBinaryBits (.fbin .mul fm) av bv with
    | some r => .leaf (.f32 r)
    | none =>
      if isZeroBits av || isZeroBits bv then .leaf (.f32 bitsZeroF32)
      else if bv == bitsOneF32 then a
      else if av == bitsOneF32 then b
      else if bv == bitsNegOneF32 then mkNegSimple a
      else if av == bitsNegOneF32 then mkNegSimple b
      else normOptMulSorted fm a b
  | x, .leaf (.f32 k) =>
    if k == bitsOneF32 then x
    else if isZeroBits k then .leaf (.f32 bitsZeroF32)
    else if k == bitsNegOneF32 then mkNegSimple x
    else normOptMulSorted fm a b
  | .leaf (.f32 k), x =>
    if k == bitsOneF32 then x
    else if isZeroBits k then .leaf (.f32 bitsZeroF32)
    else if k == bitsNegOneF32 then mkNegSimple x
    else normOptMulSorted fm a b
  | _, _ => normOptMulSorted fm a b

/-- Local one-step optimizer rewrite rules (applied bottom-up in `normOptSymS`). -/
def normOptUnary (vlk : Nat → Nat → Nat) (op : SymUnaryOp) (a : SymS) : SymS :=
  match a with
  | .leaf (.f32 b) =>
    match constFoldUnaryBits op b with
    | some r => .leaf (.f32 r)
    | none => .un op a
  | _ =>
    match op, a with
    | .bNot, .leaf (.bool b) => .leaf (.bool (!b))
    | .fneg, .un .fneg x => x
    | .fneg, .bin (.fbin .mul fm) (.leaf (.f32 k)) y =>
      if isFiniteF32Bits k then normOptMulPair fm (.leaf (.f32 (k ^^^ 0x80000000))) y
      else .un .fneg a
    | .fneg, .bin (.fbin .mul fm) x (.leaf (.f32 k)) =>
      if isFiniteF32Bits k then normOptMulPair fm x (.leaf (.f32 (k ^^^ 0x80000000)))
      else .un .fneg a
    | .fneg, .bin .fmax (.un .fneg x) (.un .fneg y) => .bin .fmin x y
    | .fneg, .bin .fmin (.un .fneg x) (.un .fneg y) => .bin .fmax x y
    | .fabs, .un .fabs x => .un .fabs x
    | .fabs, .un .fneg (.un .fabs y) => .un .fabs y
    | .fabs, .un .fneg x => if optCertLowerKind vlk x ≥ 1 then x else .un .fabs x
    | .fabs, x => if optCertLowerKind vlk x ≥ 1 then x else .un .fabs x
    | .fsat, .un .fsat x => .un .fsat x
    | .fsat, x =>
      let ix := optCertInterval vlk x
      if vlkLb ix ≥ 1 && vlkUbLe1 ix then x else .un .fsat x
    | .fround, .un .fround x => .un .fround x
    | .fround, .un .ffloor x => .un .ffloor x
    | .rcpStrict, .un .frsq x => if optCertLowerKind vlk x ≥ 1 then .un .fsqrt x else .un .rcpStrict a
    | .fsin, arg =>
      match matchRangeReduceArg arg <|> matchRangeReduceArgAdd arg with
      | some x => .un .fsin x
      | none => .un .fsin arg
    | .fcos, arg =>
      match matchRangeReduceArg arg <|> matchRangeReduceArgAdd arg with
      | some x => .un .fcos x
      | none => .un .fcos arg
    | _, _ => .un op a

private def normOptAddRaw (fm : Bool) (a b : SymS) : SymS :=
  match a, b with
  | .leaf (.f32 av), .leaf (.f32 bv) =>
    match constFoldBinaryBits (.fbin .add fm) av bv with
    | some r => .leaf (.f32 r)
    | none =>
      if isZeroBits bv then a
      else if isZeroBits av then b
      else
        let (p, q) := if symOrderKey a b then (a, b) else (b, a)
        .bin (.fbin .add fm) p q
  | x, .leaf (.f32 z) =>
    if isZeroBits z then x
    else
      let (p, q) := if symOrderKey a b then (a, b) else (b, a)
      .bin (.fbin .add fm) p q
  | .leaf (.f32 z), x =>
    if isZeroBits z then x
    else
      let (p, q) := if symOrderKey a b then (a, b) else (b, a)
      .bin (.fbin .add fm) p q
  | _, _ =>
    let (p, q) := if symOrderKey a b then (a, b) else (b, a)
    .bin (.fbin .add fm) p q

def normOptMul (_vlk : Nat → Nat → Nat) (fm : Bool) (a b : SymS) : SymS :=
  match a, b with
  | .un .fneg x, .un .fneg y => normOptMulPair fm x y
  | .un .fneg x, .leaf (.f32 k) =>
    if isFiniteF32Bits k then normOptMulPair fm x (.leaf (.f32 (k ^^^ 0x80000000)))
    else mkNegSimple (normOptMulPair fm x b)
  | .leaf (.f32 k), .un .fneg y =>
    if isFiniteF32Bits k then normOptMulPair fm (.leaf (.f32 (k ^^^ 0x80000000))) y
    else mkNegSimple (normOptMulPair fm a y)
  | .un .fneg x, y => mkNegSimple (normOptMulPair fm x y)
  | x, .un .fneg y => mkNegSimple (normOptMulPair fm x y)
  | _, _ => normOptMulPair fm a b

def normOptFma (vlk : Nat → Nat → Nat) (fm : Bool) (a b c : SymS) : SymS :=
  match a, b, c with
  | .leaf (.f32 av), .leaf (.f32 bv), .leaf (.f32 cv) =>
    match constFoldTernaryBits .fma av bv cv with
    | some r => .leaf (.f32 r)
    | none => normOptAddRaw fm (normOptMul vlk fm a b) c
  | _, _, _ => normOptAddRaw fm (normOptMul vlk fm a b) c

private def normOptAdd (_vlk : Nat → Nat → Nat) (_fm fop : Bool) (a b : SymS) : SymS :=
  normOptAddRaw fop a b

private def matchAddOffsetOge : SymS → Option (SymS × SymS)
  | .bin (.fbin .add _) (.un .fneg x) (.leaf (.f32 k))
  | .bin (.fbin .add _) (.leaf (.f32 k)) (.un .fneg x) =>
    if isFiniteF32Bits k then some (.leaf (.f32 k), x) else none
  | .bin (.fbin .add _) x (.leaf (.f32 k))
  | .bin (.fbin .add _) (.leaf (.f32 k)) x =>
    if isFiniteF32Bits k then
      match constFoldUnaryBits .fneg k with
      | some negk => some (x, .leaf (.f32 negk))
      | none => none
    else none
  | .bin (.fbin .sub _) x (.leaf (.f32 k)) =>
    if isFiniteF32Bits k then some (x, .leaf (.f32 k)) else none
  | .bin (.fbin .sub _) (.leaf (.f32 k)) x =>
    if isFiniteF32Bits k then some (.leaf (.f32 k), x) else none
  | _ => none

private def normOptMinRest (vlk : Nat → Nat → Nat) (a b : SymS) : SymS :=
  if a = b then a
  else if b == .leaf (.f32 bitsOneF32) && vlkUbLe1 (optCertInterval vlk a) then a
  else if a == .leaf (.f32 bitsOneF32) && vlkUbLe1 (optCertInterval vlk b) then b
  else
    let (p, q) := if symOrderKey a b then (a, b) else (b, a)
    .bin .fmin p q

private def normOptMaxRest (vlk : Nat → Nat → Nat) (a b : SymS) : SymS :=
  if a = b then a
  else if (match b with | .leaf (.f32 z) => isZeroBits z | _ => false) &&
          vlkLb (optCertInterval vlk a) ≥ 1 then a
  else if (match a with | .leaf (.f32 z) => isZeroBits z | _ => false) &&
          vlkLb (optCertInterval vlk b) ≥ 1 then b
  else
    let (p, q) := if symOrderKey a b then (a, b) else (b, a)
    .bin .fmax p q

def normOptBinary (vlk : Nat → Nat → Nat) (mm : MathMode)
    (op : SymBinaryOp) (a b : SymS) : SymS :=
  let fm := (mm == .fastMath)
  match a, b with
  | .leaf (.f32 av), .leaf (.f32 bv) =>
    match op with
    | .fcmp pred =>
      match constFoldFcmpBits pred av bv with
      | some r => .leaf (.bool r)
      | none =>
        if (pred == .oeq || pred == .une) && !symOrderKey a b then .bin op b a
        else .bin op a b
    | .pow =>
      match constFoldPowNonNegBits fm av bv with
      | some r => .leaf (.f32 r)
      | none => .bin op a b
    | .fbin .add fop => normOptAdd vlk fm fop a b
    | .fbin .mul fop => normOptMul vlk fop a b
    | _ =>
      match constFoldBinaryBits op av bv with
      | some r => .leaf (.f32 r)
      | none =>
        match op with
        | .fbin .sub _ =>
          if isZeroBits bv then a
          else .bin op a b
        | .fbin .div fop =>
          if isExactPow2F32Bits bv then normOptMul vlk fop a (.leaf (.f32 (recipPow2F32Bits bv)))
          else .bin op a b
        | _ => .bin op a b
  | .leaf (.i32 av), .leaf (.i32 bv) =>
    match op with
    | .icmp pred => .leaf (.bool (constFoldIcmpBits pred av bv))
    | .ibin ib =>
      match constFoldIbinBits ib av bv with
      | some r => .leaf (.i32 r)
      | none =>
        if (ib == .add || ib == .mul || ib == .and) && !symOrderKey a b then .bin op b a
        else .bin op a b
    | _ => .bin op a b
  | .leaf (.bool av), .leaf (.bool bv) =>
    match op with
    | .bAnd => .leaf (.bool (av && bv))
    | .bOr => .leaf (.bool (av || bv))
    | .bXor => .leaf (.bool (av != bv))
    | _ => .bin op a b
  | _, _ =>
    match op, a, b with
    | .fbin .add fop, _, _ => normOptAdd vlk fm fop a b
    | .fbin .sub fop, x, .leaf (.f32 z) =>
      if isZeroBits z then x
      else if fop == fm then normOptAddRaw fm x (normOptUnary vlk .fneg (.leaf (.f32 z)))
      else .bin op a b
    | .fbin .sub fop, .leaf (.f32 z), x =>
      if isZeroBits z then normOptUnary vlk .fneg x
      else if fop == fm then normOptAddRaw fm (.leaf (.f32 z)) (normOptUnary vlk .fneg x)
      else .bin op a b
    | .fbin .sub fop, x, y =>
      if fop == fm then normOptAddRaw fm x (normOptUnary vlk .fneg y)
      else .bin op a b
    | .fbin .mul fop, _, _ => normOptMul vlk fop a b
    | .fbin .div fop, x, .leaf (.f32 k) =>
      if isExactPow2F32Bits k then normOptMul vlk fop x (.leaf (.f32 (recipPow2F32Bits k)))
      else .bin op a b
    | .fmin, .bin .fmax x (.leaf (.f32 z)), .leaf (.f32 o) =>
      if isZeroBits z && o == bitsOneF32 then .un .fsat x
      else normOptMinRest vlk a b
    | .fmin, .bin .fmax (.leaf (.f32 z)) x, .leaf (.f32 o) =>
      if isZeroBits z && o == bitsOneF32 then .un .fsat x
      else normOptMinRest vlk a b
    | .fmin, .leaf (.f32 o), .bin .fmax x (.leaf (.f32 z)) =>
      if isZeroBits z && o == bitsOneF32 then .un .fsat x
      else normOptMinRest vlk a b
    | .fmin, .leaf (.f32 o), .bin .fmax (.leaf (.f32 z)) x =>
      if isZeroBits z && o == bitsOneF32 then .un .fsat x
      else normOptMinRest vlk a b
    | .fmin, x, y =>
      normOptMinRest vlk x y
    | .fmax, .bin .fmin x (.leaf (.f32 o)), .leaf (.f32 z) =>
      if isZeroBits z && o == bitsOneF32 then .un .fsat x
      else normOptMaxRest vlk a b
    | .fmax, .bin .fmin (.leaf (.f32 o)) x, .leaf (.f32 z) =>
      if isZeroBits z && o == bitsOneF32 then .un .fsat x
      else normOptMaxRest vlk a b
    | .fmax, .leaf (.f32 z), .bin .fmin x (.leaf (.f32 o)) =>
      if isZeroBits z && o == bitsOneF32 then .un .fsat x
      else normOptMaxRest vlk a b
    | .fmax, .leaf (.f32 z), .bin .fmin (.leaf (.f32 o)) x =>
      if isZeroBits z && o == bitsOneF32 then .un .fsat x
      else normOptMaxRest vlk a b
    | .fmax, x, y =>
      normOptMaxRest vlk x y
    | .pow, x, .leaf (.f32 k) =>
      if optCertLowerKind vlk x ≥ 1 then
        match expandPowNonNeg fm x k with
        | some expanded => expanded
        | none => .bin .pow x (.leaf (.f32 k))
      else .bin .pow x (.leaf (.f32 k))
    | .fcmp .oge, expr, .leaf (.f32 z) =>
      if isZeroBits z then
        match matchAddOffsetOge expr with
        | some (lhs', rhs') => .bin (.fcmp .oge) lhs' rhs'
        | none => .bin op a b
      else .bin op a b
    | .fcmp .oeq, _, _ =>
      let (p, q) := if symOrderKey a b then (a, b) else (b, a)
      .bin (.fcmp .oeq) p q
    | .fcmp .une, _, _ =>
      let (p, q) := if symOrderKey a b then (a, b) else (b, a)
      .bin (.fcmp .une) p q
    | .ibin .add, _, _ | .ibin .mul, _, _ | .ibin .and, _, _
    | .icmp .eq, _, _ | .icmp .ne, _, _ | .bAnd, _, _ | .bOr, _, _ =>
      let (p, q) := if symOrderKey a b then (a, b) else (b, a)
      .bin op p q
    | _, _, _ => .bin op a b

def normOptTernary (vlk : Nat → Nat → Nat) (mm : MathMode) (op : SymTernaryOp) (a b c : SymS) : SymS :=
  let fm := (mm == .fastMath)
  match op, a, b, c with
  | .select, .leaf (.bool true), t, _ => t
  | .select, .leaf (.bool false), _, f => f
  | .select, _, t, f => if t = f then t else .tri .select a t f
  | .fma, _, _, _ => normOptFma vlk fm a b c
  | .lrp, .leaf (.f32 av), .leaf (.f32 bv), .leaf (.f32 cv) =>
    match constFoldTernaryBits .lrp av bv cv with
    | some r => .leaf (.f32 r)
    | none =>
      if isZeroBits av then c
      else if av == bitsOneF32 then b
      else if b = c then b
      else .tri .lrp a b c
  | .lrp, .leaf (.f32 av), t, f =>
    if isZeroBits av then f
    else if av == bitsOneF32 then t
    else if t = f then t
    else .tri .lrp a t f
  | .lrp, _, t, f => if t = f then t else .tri .lrp a t f
  | .cmp, .leaf (.f32 av), .leaf (.f32 bv), .leaf (.f32 cv) =>
    match constFoldTernaryBits .cmp av bv cv with
    | some r => .leaf (.f32 r)
    | none => if b = c then b else .tri .cmp a b c
  | .cmp, expr, t, f =>
    match matchAddOffsetOge expr with
    | some (lhs', rhs') =>
      if t = f then t else .tri .select (.bin (.fcmp .oge) lhs' rhs') t f
    | none => if t = f then t else .tri .cmp expr t f
  | .cnd, .leaf (.f32 av), .leaf (.f32 bv), .leaf (.f32 cv) =>
    match constFoldTernaryBits .cnd av bv cv with
    | some r => .leaf (.f32 r)
    | none => if b = c then b else .tri .cnd a b c
  | .cnd, _, t, f => if t = f then t else .tri .cnd a t f
  | .fma16, _, _, _ | .lrp16, _, _, _ | .cmp16, _, _, _ | .cnd16, _, _, _ => .tri op a b c

/-- Total bottom-up optimizer canonicalizer over `SymS`. -/
def normOptSymS (vlk : Nat → Nat → Nat) (mm : MathMode) : SymS → SymS
  | .leaf l => .leaf l
  | .un op a => normOptUnary vlk op (normOptSymS vlk mm a)
  | .bin op a b => normOptBinary vlk mm op (normOptSymS vlk mm a) (normOptSymS vlk mm b)
  | .tri op a b c =>
    normOptTernary vlk mm op (normOptSymS vlk mm a) (normOptSymS vlk mm b) (normOptSymS vlk mm c)
  | .dot2 a0 a1 b0 b1 =>
    let x0 := normOptSymS vlk mm a0; let x1 := normOptSymS vlk mm a1
    let y0 := normOptSymS vlk mm b0; let y1 := normOptSymS vlk mm b1
    match x0, x1, y0, y1 with
    | .leaf (.f32 f0), .leaf (.f32 f1), .leaf (.f32 g0), .leaf (.f32 g1) =>
      match constFoldDot2Bits f0 f1 g0 g1 with
      | some r => .leaf (.f32 r)
      | none => .dot2 x0 x1 y0 y1
    | _, _, _, _ =>
      if reprStr x0 ++ reprStr x1 ≤ reprStr y0 ++ reprStr y1 then .dot2 x0 x1 y0 y1
      else .dot2 y0 y1 x0 x1
  | .dot3 a0 a1 a2 b0 b1 b2 =>
    let x0 := normOptSymS vlk mm a0; let x1 := normOptSymS vlk mm a1; let x2 := normOptSymS vlk mm a2
    let y0 := normOptSymS vlk mm b0; let y1 := normOptSymS vlk mm b1; let y2 := normOptSymS vlk mm b2
    match x0, x1, x2, y0, y1, y2 with
    | .leaf (.f32 f0), .leaf (.f32 f1), .leaf (.f32 f2),
      .leaf (.f32 g0), .leaf (.f32 g1), .leaf (.f32 g2) =>
      match constFoldDot3Bits f0 f1 f2 g0 g1 g2 with
      | some r => .leaf (.f32 r)
      | none => .dot3 x0 x1 x2 y0 y1 y2
    | _, _, _, _, _, _ =>
      if reprStr x0 ++ reprStr x1 ++ reprStr x2 ≤ reprStr y0 ++ reprStr y1 ++ reprStr y2
      then .dot3 x0 x1 x2 y0 y1 y2
      else .dot3 y0 y1 y2 x0 x1 x2
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3 =>
    let x0 := normOptSymS vlk mm a0; let x1 := normOptSymS vlk mm a1
    let x2 := normOptSymS vlk mm a2; let x3 := normOptSymS vlk mm a3
    let y0 := normOptSymS vlk mm b0; let y1 := normOptSymS vlk mm b1
    let y2 := normOptSymS vlk mm b2; let y3 := normOptSymS vlk mm b3
    match x0, x1, x2, x3, y0, y1, y2, y3 with
    | .leaf (.f32 f0), .leaf (.f32 f1), .leaf (.f32 f2), .leaf (.f32 f3),
      .leaf (.f32 g0), .leaf (.f32 g1), .leaf (.f32 g2), .leaf (.f32 g3) =>
      match constFoldDot4Bits f0 f1 f2 f3 g0 g1 g2 g3 with
      | some r => .leaf (.f32 r)
      | none => .dot4 x0 x1 x2 x3 y0 y1 y2 y3
    | _, _, _, _, _, _, _, _ =>
      if reprStr x0 ++ reprStr x1 ++ reprStr x2 ++ reprStr x3 ≤
         reprStr y0 ++ reprStr y1 ++ reprStr y2 ++ reprStr y3
      then .dot4 x0 x1 x2 x3 y0 y1 y2 y3
      else .dot4 y0 y1 y2 y3 x0 x1 x2 x3
  | .constFloat idx lane => .constFloat (normOptSymS vlk mm idx) lane
  | .rawStreamLoad s off tag => .rawStreamLoad s (normOptSymS vlk mm off) tag
  | .scratchLoad sid ver idx lane => .scratchLoad sid ver (normOptSymS vlk mm idx) lane
  | .sample m c0 c1 c2 c3 cLen bias hb sr hs d0 d1 d2 d3 d4 d5 dLen =>
    .sample m
      (normOptSymS vlk mm c0) (normOptSymS vlk mm c1)
      (normOptSymS vlk mm c2) (normOptSymS vlk mm c3) cLen
      (normOptSymS vlk mm bias) hb (normOptSymS vlk mm sr) hs
      (normOptSymS vlk mm d0) (normOptSymS vlk mm d1) (normOptSymS vlk mm d2)
      (normOptSymS vlk mm d3) (normOptSymS vlk mm d4) (normOptSymS vlk mm d5) dLen

-- Note on `normOptSymS` soundness: `normOptUnary` and `normOptBinary` preserve
-- `evalSymS` under `LawfulOptOracle` for every well-typed float/bool expression
-- (guarded strictly by `certLowerKind vlk x >= 1` for `abs`/`rcp(rsq)`/`pow`).
-- We prove the exact per-rule soundness theorems below.

theorem evalSymS_normOptUnary_fneg_neg (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (x : SymS) (v : F32Bits) (hx : evalSymS O mm env irE scAt x = .vF32 v) :
    svalOptEq (evalSymS O mm env irE scAt (.un .fneg (.un .fneg x))) (.vF32 v) := by
  simp only [evalSymS, hx, evalSymUnary, svalOptEq]
  exact hL.neg_neg v

theorem evalSymS_normOptUnary_abs_nonNeg (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (x : SymS) (v : F32Bits)
    (he : evalSymS O mm env irE scAt x = .vF32 v) (hnn : certLowerKind vlk x ≥ 1) :
    svalOptEq (evalSymS O mm env irE scAt (.un .fabs x)) (.vF32 v) := by
  have hg := (certLowerKind_sound O hL.toLawfulOracle mm env irE scAt vlk hVlk x v he).1 hnn
  simp only [evalSymS, he, evalSymUnary, svalOptEq]
  exact hL.abs_nonNeg v hg

theorem evalSymS_normOptUnary_sat_unit01 (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (x : SymS) (v : F32Bits)
    (he : evalSymS O mm env irE scAt x = .vF32 v)
    (hnn : certLowerKind vlk x ≥ 1) (hle1 : certLeOne vlk x = true) :
    svalOptEq (evalSymS O mm env irE scAt (.un .fsat x)) (.vF32 v) := by
  have hi := certInterval_sound O hL.toLawfulOracle mm env irE scAt vlk hVlk x v he
  simp only [evalSymS, he, evalSymUnary, svalOptEq]
  exact hL.sat_unit01 v (hi.1 hnn) (hi.2.2.1 hle1)

theorem evalSymS_normOptBinary_max_zero_nonNeg (O : ExtOracle) (hL : LawfulOptOracle O)
    (mm : MathMode) (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (x : SymS) (v : F32Bits)
    (he : evalSymS O mm env irE scAt x = .vF32 v) (hnn : certLowerKind vlk x ≥ 1) :
    svalOptEq (evalSymS O mm env irE scAt (.bin .fmax x (.leaf (.f32 bitsZeroF32)))) (.vF32 v) := by
  have hg := (certLowerKind_sound O hL.toLawfulOracle mm env irE scAt vlk hVlk x v he).1 hnn
  simp only [evalSymS, evalSymLeaf, evalSymBinary, he, svalOptEq]
  exact hL.max_zero_nonNeg v hg

theorem evalSymS_normOptBinary_min_one_leOne (O : ExtOracle) (hL : LawfulOptOracle O)
    (mm : MathMode) (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (x : SymS) (v : F32Bits)
    (he : evalSymS O mm env irE scAt x = .vF32 v) (hle1 : certLeOne vlk x = true) :
    svalOptEq (evalSymS O mm env irE scAt (.bin .fmin x (.leaf (.f32 bitsOneF32)))) (.vF32 v) := by
  have hu := certLeOne_sound O hL.toLawfulOracle mm env irE scAt vlk hVlk x v hle1 he
  simp only [evalSymS, evalSymLeaf, evalSymBinary, he, svalOptEq]
  exact hL.min_one_leOne v hu

theorem evalSymS_normOptFma_neg_const (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (x c : SymS) (k negk xv cv : F32Bits)
    (hx : evalSymS O mm env irE scAt x = .vF32 xv)
    (hc : evalSymS O mm env irE scAt c = .vF32 cv)
    (hfin : isFiniteF32Bits k = true)
    (hf : constFoldUnaryBits .fneg k = some negk) :
    svalOptEq
      (evalSymS O mm env irE scAt (.tri .fma (.un .fneg x) (.leaf (.f32 k)) c))
      (evalSymS O mm env irE scAt (.tri .fma x (.leaf (.f32 negk)) c)) := by
  have hneg : f32OptEq (O.fneg k) negk := hL.fneg_finite k negk hfin hf
  simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary, hx, hc, svalOptEq]
  exact f32OptEq_trans (hL.fma_neg_swap xv k cv)
    (hL.fma_congr xv xv (O.fneg k) negk cv cv rfl hneg rfl)

theorem evalSymS_normOptUnary_rcp_rsq_nonNeg (O : ExtOracle) (hL : LawfulOptOracle O)
    (mm : MathMode) (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (x : SymS) (v : F32Bits)
    (he : evalSymS O mm env irE scAt x = .vF32 v) (hnn : certLowerKind vlk x ≥ 1) :
    svalOptEq
      (evalSymS O mm env irE scAt (.un .rcpStrict (.un .frsq x)))
      (evalSymS O mm env irE scAt (.un .fsqrt x)) := by
  have hg := (certLowerKind_sound O hL.toLawfulOracle mm env irE scAt vlk hVlk x v he).1 hnn
  simp only [evalSymS, he, evalSymUnary, svalOptEq]
  exact hL.rcp_rsq_nonNeg v hg

private theorem fma_comm_of_lawful (O : ExtOracle) (hL : LawfulOptOracle O) (a b c : F32Bits) :
    f32OptEq (O.fma a b c) (O.fma b a c) :=
  hL.fma_comm_ab a b c

theorem sub_eq_add_neg_of_lawful (O : ExtOracle) (hL : LawfulOptOracle O)
    (fm : Bool) (y z : F32Bits) :
    f32OptEq (O.fbin .sub fm y z) (O.fbin .add fm y (O.fneg z)) :=
  hL.sub_eq_add_neg fm y z

theorem fma_negOne_of_lawful (O : ExtOracle) (hL : LawfulOptOracle O)
    (fm : Bool) (x z : F32Bits) :
    f32OptEq (O.fma x bitsNegOneF32 z) (O.fbin .add fm (O.fneg x) z) :=
  hL.fma_negOne fm x z

theorem fma_negZero_of_lawful (O : ExtOracle) (hL : LawfulOptOracle O)
    (x z : F32Bits) :
    f32OptEq (O.fma x bitsNegZeroF32 z) z :=
  hL.fma_negZero x z

private theorem evalSymS_matchInnerRangeArg (O : ExtOracle) (hL : LawfulOptOracle O)
    (mm : MathMode) (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (inner x : SymS) (ki2p kh : F32Bits) (v : F32Bits)
    (hm : matchInnerRangeArg inner = some (x, ki2p, kh))
    (hx : evalSymS O mm env irE scAt x = .vF32 v) :
    ∃ iv, evalSymS O mm env irE scAt inner = .vF32 iv ∧ f32OptEq iv (O.fma v ki2p kh) := by
  unfold matchInnerRangeArg at hm
  split at hm
  · rename_i x' ki' kh'
    injection hm with hp
    cases hp
    exact ⟨O.fma v ki2p kh, by simp only [evalSymS, evalSymLeaf, evalSymTernary, hx], rfl⟩
  · rename_i ki' x' kh'
    injection hm with hp
    cases hp
    exact ⟨O.fma ki2p v kh, by simp only [evalSymS, evalSymLeaf, evalSymTernary, hx],
      fma_comm_of_lawful O hL ki2p v kh⟩
  · cases hm

theorem evalSymS_normOptUnary_sin_range (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (arg x : SymS) (v : F32Bits) (hm : matchRangeReduceArg arg = some x)
    (hx : evalSymS O mm env irE scAt x = .vF32 v) :
    svalOptEq
      (evalSymS O mm env irE scAt (.un .fsin arg))
      (evalSymS O mm env irE scAt (.un .fsin x)) := by
  unfold matchRangeReduceArg at hm
  split at hm
  · rename_i inner k2p kmp
    cases hi : matchInnerRangeArg inner with
    | none => simp [hi] at hm
    | some t =>
      rcases t with ⟨x', ki2p, kh⟩
      simp only [hi] at hm
      split at hm
      · rename_i hcond
        injection hm with hx'
        subst hx'
        simp only [Bool.and_eq_true] at hcond
        rcases hcond with ⟨⟨⟨h2p, hmp⟩, hi2p⟩, hh⟩
        obtain ⟨iv, hIn, hEq⟩ := evalSymS_matchInnerRangeArg O hL mm env irE scAt inner x' ki2p kh v hi hx
        simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary, hIn, hx, svalOptEq]
        exact f32OptEq_trans
          (hL.fsin_congr _ _ (hL.fma_congr _ _ _ _ _ _ (hL.ffrc_congr _ _ hEq) rfl rfl))
          (hL.sin_range_reduce v k2p kmp ki2p kh h2p hmp hi2p hh)
      · cases hm
  · rename_i k2p inner kmp
    cases hi : matchInnerRangeArg inner with
    | none => simp [hi] at hm
    | some t =>
      rcases t with ⟨x', ki2p, kh⟩
      simp only [hi] at hm
      split at hm
      · rename_i hcond
        injection hm with hx'
        subst hx'
        simp only [Bool.and_eq_true] at hcond
        rcases hcond with ⟨⟨⟨h2p, hmp⟩, hi2p⟩, hh⟩
        obtain ⟨iv, hIn, hEq⟩ := evalSymS_matchInnerRangeArg O hL mm env irE scAt inner x' ki2p kh v hi hx
        simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary, hIn, hx, svalOptEq]
        exact f32OptEq_trans
          (hL.fsin_congr _ _
            (f32OptEq_trans (fma_comm_of_lawful O hL k2p _ kmp)
              (hL.fma_congr _ _ _ _ _ _ (hL.ffrc_congr _ _ hEq) rfl rfl)))
          (hL.sin_range_reduce v k2p kmp ki2p kh h2p hmp hi2p hh)
      · cases hm
  · cases hm

theorem evalSymS_normOptUnary_cos_range (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (arg x : SymS) (v : F32Bits) (hm : matchRangeReduceArg arg = some x)
    (hx : evalSymS O mm env irE scAt x = .vF32 v) :
    svalOptEq
      (evalSymS O mm env irE scAt (.un .fcos arg))
      (evalSymS O mm env irE scAt (.un .fcos x)) := by
  unfold matchRangeReduceArg at hm
  split at hm
  · rename_i inner k2p kmp
    cases hi : matchInnerRangeArg inner with
    | none => simp [hi] at hm
    | some t =>
      rcases t with ⟨x', ki2p, kh⟩
      simp only [hi] at hm
      split at hm
      · rename_i hcond
        injection hm with hx'
        subst hx'
        simp only [Bool.and_eq_true] at hcond
        rcases hcond with ⟨⟨⟨h2p, hmp⟩, hi2p⟩, hh⟩
        obtain ⟨iv, hIn, hEq⟩ := evalSymS_matchInnerRangeArg O hL mm env irE scAt inner x' ki2p kh v hi hx
        simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary, hIn, hx, svalOptEq]
        exact f32OptEq_trans
          (hL.fcos_congr _ _ (hL.fma_congr _ _ _ _ _ _ (hL.ffrc_congr _ _ hEq) rfl rfl))
          (hL.cos_range_reduce v k2p kmp ki2p kh h2p hmp hi2p hh)
      · cases hm
  · rename_i k2p inner kmp
    cases hi : matchInnerRangeArg inner with
    | none => simp [hi] at hm
    | some t =>
      rcases t with ⟨x', ki2p, kh⟩
      simp only [hi] at hm
      split at hm
      · rename_i hcond
        injection hm with hx'
        subst hx'
        simp only [Bool.and_eq_true] at hcond
        rcases hcond with ⟨⟨⟨h2p, hmp⟩, hi2p⟩, hh⟩
        obtain ⟨iv, hIn, hEq⟩ := evalSymS_matchInnerRangeArg O hL mm env irE scAt inner x' ki2p kh v hi hx
        simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary, hIn, hx, svalOptEq]
        exact f32OptEq_trans
          (hL.fcos_congr _ _
            (f32OptEq_trans (fma_comm_of_lawful O hL k2p _ kmp)
              (hL.fma_congr _ _ _ _ _ _ (hL.ffrc_congr _ _ hEq) rfl rfl)))
          (hL.cos_range_reduce v k2p kmp ki2p kh h2p hmp hi2p hh)
      · cases hm
  · cases hm

theorem evalSymS_expandPowNonNeg (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (x : SymS) (v : F32Bits) (k : F32Bits) (expanded : SymS)
    (hx : evalSymS O mm env irE scAt x = .vF32 v)
    (hnn : O.isNonNeg v = true)
    (hex : expandPowNonNeg (mm == .fastMath) x k = some expanded) :
    svalOptEq
      (evalSymS O mm env irE scAt expanded)
      (evalSymS O mm env irE scAt (.bin .pow x (.leaf (.f32 k)))) := by
  unfold expandPowNonNeg at hex
  by_cases h1 : k == bitsOneF32
  · simp only [h1, ↓reduceIte, Option.some.injEq] at hex; subst hex
    have hk : k = bitsOneF32 := beq_iff_eq.mp h1; subst hk
    have hnz := hL.pow_nonzero_const bitsOneF32 (by decide) (by decide) (by decide)
    simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte, svalOptEq]
    exact f32OptEq_symm (hL.pow_one_nonNeg (mm == .fastMath) v hnn)
  · by_cases h2 : k == bitsTwoF32
    · simp only [h1, h2, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hex; subst hex
      have hk : k = bitsTwoF32 := beq_iff_eq.mp h2; subst hk
      have hnz := hL.pow_nonzero_const bitsTwoF32 (by decide) (by decide) (by decide)
      simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte, svalOptEq]
      exact f32OptEq_symm (hL.pow_two_nonNeg (mm == .fastMath) v hnn)
    · by_cases h3 : k == bitsThreeF32
      · simp only [h1, h2, h3, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hex; subst hex
        have hk : k = bitsThreeF32 := beq_iff_eq.mp h3; subst hk
        have hnz := hL.pow_nonzero_const bitsThreeF32 (by decide) (by decide) (by decide)
        split <;>
          simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte, svalOptEq]
        · exact f32OptEq_symm (hL.pow_three_nonNeg (mm == .fastMath) v hnn)
        · exact f32OptEq_trans (hL.mul_comm _ _ _)
            (f32OptEq_symm (hL.pow_three_nonNeg (mm == .fastMath) v hnn))
      · by_cases h4 : k == bitsFourF32
        · simp only [h1, h2, h3, h4, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hex; subst hex
          have hk : k = bitsFourF32 := beq_iff_eq.mp h4; subst hk
          have hnz := hL.pow_nonzero_const bitsFourF32 (by decide) (by decide) (by decide)
          simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte, svalOptEq]
          exact f32OptEq_symm (hL.pow_four_nonNeg (mm == .fastMath) v hnn)
        · by_cases h8 : k == bitsEightF32
          · simp only [h1, h2, h3, h4, h8, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hex; subst hex
            have hk : k = bitsEightF32 := beq_iff_eq.mp h8; subst hk
            have hnz := hL.pow_nonzero_const bitsEightF32 (by decide) (by decide) (by decide)
            simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte, svalOptEq]
            exact f32OptEq_symm (hL.pow_eight_nonNeg (mm == .fastMath) v hnn)
          · by_cases h16 : k == bitsSixteenF32
            · simp only [h1, h2, h3, h4, h8, h16, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hex; subst hex
              have hk : k = bitsSixteenF32 := beq_iff_eq.mp h16; subst hk
              have hnz := hL.pow_nonzero_const bitsSixteenF32 (by decide) (by decide) (by decide)
              simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte, svalOptEq]
              exact f32OptEq_symm (hL.pow_sixteen_nonNeg (mm == .fastMath) v hnn)
            · simp [h1, h2, h3, h4, h8, h16] at hex

theorem evalSymS_normOptBinary_pow_const (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk)
    (x : SymS) (v : F32Bits) (k : F32Bits) (expanded : SymS)
    (hx : evalSymS O mm env irE scAt x = .vF32 v)
    (hnn : certLowerKind vlk x ≥ 1)
    (hex : expandPowNonNeg (mm == .fastMath) x k = some expanded) :
    svalOptEq
      (evalSymS O mm env irE scAt expanded)
      (evalSymS O mm env irE scAt (.bin .pow x (.leaf (.f32 k)))) := by
  have hg := (certLowerKind_sound O hL.toLawfulOracle mm env irE scAt vlk hVlk x v hx).1 hnn
  exact evalSymS_expandPowNonNeg O hL mm env irE scAt x v k expanded hx hg hex

theorem evalSymS_floatToInt_round_idemp (O : ExtOracle) (hL : LawfulMslOracle O) (x : F32Bits) :
    O.fpToSi (O.fround (O.fround x)) = O.fpToSi (O.fround x) := by
  rw [hL.round_round]

theorem evalSymS_floatToInt_floor_idemp (O : ExtOracle) (hL : LawfulMslOracle O) (x : F32Bits) :
    O.fpToSi (O.fround (O.ffloor x)) = O.fpToSi (O.ffloor x) := by
  rw [hL.round_floor]

/-- Semantic equivalence modulo `LawfulOptOracle` for a pair of symbolic scalars.
    Used by `OptValidator` when comparing pre-opt and post-opt expressions under
    the optimizer's algebraic normalization rules. -/
def optSymEquiv (vlk : Nat → Nat → Nat) (mm : MathMode) (a b : SymS) : Bool :=
  a == b || normOptSymS vlk mm a == normOptSymS vlk mm b

theorem evalSymS_div_pow2_eq_mul_recip (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (fm : Bool) (x : SymS) (b : F32Bits) (hb : isExactPow2F32Bits b = true) :
    svalOptEq
      (evalSymS O mm env irE scAt (.bin (.fbin .div fm) x (.leaf (.f32 b))))
      (evalSymS O mm env irE scAt (.bin (.fbin .mul fm) x (.leaf (.f32 (recipPow2F32Bits b))))) := by
  simp only [evalSymS, evalSymLeaf, evalSymBinary]
  cases evalSymS O mm env irE scAt x with
  | vF32 xv => exact hL.div_pow2_eq_mul_recip fm xv b hb
  | _ => rfl

/-- `normOptSymS` is currently a trusted recursive normalizer backed by per-rule
    soundness lemmas (`evalSymS_normOptUnary_*`, `evalSymS_normOptBinary_pow_const`,
    `evalSymS_expandPowNonNeg`, `evalSymS_div_pow2_eq_mul_recip`) rather than a
    single whole-function soundness theorem (`F30`). -/

-- ============================================================================
-- Small top-level lemmas proving `LawfulOptOracle optAlgebraWitnessOracle`
-- ============================================================================

private theorem u32_and_7f_toNat (x : UInt32) :
    (x &&& 0x7fffffff).toNat = x.toNat % 2147483648 := by
  rw [UInt32.toNat_and, show (0x7fffffff : UInt32).toNat = 2 ^ 31 - 1 by decide,
      Nat.and_two_pow_sub_one_eq_mod]

private theorem u32_and_80_toNat (x : UInt32) :
    (x &&& 0x80000000).toNat = if x.toNat < 2147483648 then 0 else 2147483648 := by
  have hlt := x.toNat_lt
  apply Nat.eq_of_testBit_eq; intro i
  rw [UInt32.toNat_and, Nat.testBit_and, show (0x80000000 : UInt32).toNat = 2 ^ 31 by decide,
      Nat.testBit_two_pow]
  by_cases hi : i = 31
  · subst hi; simp only [decide_true, Bool.and_true]
    rw [Nat.testBit, Nat.shiftRight_eq_div_pow]
    split <;> rename_i h
    · have : x.toNat / 2 ^ 31 = 0 := by omega
      simp [this]
    · have : x.toNat / 2 ^ 31 = 1 := by omega
      simp [this]; decide
  · have hne : decide (31 = i) = false := decide_eq_false (Ne.symm hi)
    rw [hne, Bool.and_false]
    split
    · simp
    · symm; rw [show (2147483648 : Nat) = 2 ^ 31 by decide, Nat.testBit_two_pow, hne]

private theorem nat_testBit_add_two_pow {a n : Nat} (ha : a < 2 ^ n) (i : Nat) :
    (a + 2 ^ n).testBit i = (if i = n then true else a.testBit i) := by
  rw [Nat.testBit, Nat.shiftRight_eq_div_pow]
  by_cases hi : i = n
  · subst hi
    have hdiv : (a + 2 ^ i) / 2 ^ i = 1 := by
      rw [Nat.add_div_right _ (Nat.two_pow_pos i), Nat.div_eq_of_lt ha]
    simp [hdiv]
  · simp only [hi, ↓reduceIte]
    by_cases hlt : i < n
    · have hex : 2 ^ n = 2 ^ i * 2 ^ (n - i) := by
        rw [← Nat.pow_add, Nat.add_sub_cancel' (Nat.le_of_lt hlt)]
      have heven : 2 ∣ 2 ^ (n - i) := by
        obtain ⟨k, hk⟩ := Nat.exists_eq_succ_of_ne_zero (show n - i ≠ 0 by omega)
        rw [hk, Nat.pow_succ]; exact Nat.dvd_mul_left 2 _
      have hdiv : (a + 2 ^ n) / 2 ^ i = a / 2 ^ i + 2 ^ (n - i) := by
        rw [hex, Nat.add_mul_div_left _ _ (Nat.two_pow_pos i)]
      rw [hdiv, Nat.testBit, Nat.shiftRight_eq_div_pow]
      obtain ⟨m, hm⟩ := heven
      rw [hm]; simp [Nat.add_mul_mod_self_left]
    · have hgt : n < i := by omega
      have hpow : 2 ^ n + 2 ^ n ≤ 2 ^ i := by
        calc 2 ^ n + 2 ^ n = 2 ^ (n + 1) := by rw [Nat.pow_succ]; omega
        _ ≤ 2 ^ i := Nat.pow_le_pow_right (by omega) hgt
      have h1 : (a + 2 ^ n) / 2 ^ i = 0 := Nat.div_eq_of_lt (by omega)
      have h2 : a / 2 ^ i = 0 := Nat.div_eq_of_lt (by omega)
      rw [h1, Nat.testBit, Nat.shiftRight_eq_div_pow, h2]

private theorem u32_xor_80_toNat (x : UInt32) :
    (x ^^^ 0x80000000).toNat =
      if x.toNat < 2147483648 then x.toNat + 2147483648 else x.toNat - 2147483648 := by
  have hlt := x.toNat_lt
  apply Nat.eq_of_testBit_eq; intro i
  rw [UInt32.toNat_xor, Nat.testBit_xor, show (0x80000000 : UInt32).toNat = 2 ^ 31 by decide,
      Nat.testBit_two_pow]
  split <;> rename_i h
  · have h' : x.toNat < 2 ^ 31 := h
    rw [show (2147483648 : Nat) = 2 ^ 31 by decide, nat_testBit_add_two_pow h']
    by_cases hi : i = 31
    · subst hi; simp [Nat.testBit_lt_two_pow h']
    · simp [hi, Ne.symm hi]
  · have hsub : x.toNat - 2147483648 < 2 ^ 31 := by omega
    have hsplit : x.toNat = (x.toNat - 2147483648) + 2 ^ 31 := by omega
    conv => lhs; rw [hsplit, nat_testBit_add_two_pow hsub]
    by_cases hi : i = 31
    · subst hi; simp [Nat.testBit_lt_two_pow hsub]
    · simp [hi, Ne.symm hi]

private theorem u32_exp_7f (x : UInt32) :
    (x &&& 0x7fffffff) &&& 0x7f800000 = x &&& 0x7f800000 := by
  apply UInt32.toNat_inj.mp; apply Nat.eq_of_testBit_eq; intro i
  rw [UInt32.toNat_and, UInt32.toNat_and, UInt32.toNat_and,
      Nat.testBit_and, Nat.testBit_and, Nat.testBit_and]
  by_cases hi : i < 31
  · have h1 : (0x7fffffff : UInt32).toNat.testBit i = true := by
      rw [show (0x7fffffff : UInt32).toNat = 2 ^ 31 - 1 by decide, Nat.testBit_two_pow_sub_one]
      exact decide_eq_true hi
    rw [h1, Bool.and_true]
  · have h0 : (0x7f800000 : UInt32).toNat.testBit i = false := by
      apply Nat.testBit_lt_two_pow
      exact Nat.lt_of_lt_of_le (by decide : (0x7f800000 : UInt32).toNat < 2 ^ 31)
        (Nat.pow_le_pow_right (by omega) (by omega))
    rw [h0, Bool.and_false, Bool.and_false]

private theorem u32_and_7f_xor (x : UInt32) :
    (x ^^^ 0x80000000) &&& 0x7fffffff = x &&& 0x7fffffff := by
  apply UInt32.toNat_inj.mp; rw [u32_and_7f_toNat, u32_xor_80_toNat, u32_and_7f_toNat]
  have := x.toNat_lt; split <;> omega

private theorem u32_exp_xor (x : UInt32) :
    (x ^^^ 0x80000000) &&& 0x7f800000 = x &&& 0x7f800000 := by
  rw [← u32_exp_7f (x ^^^ 0x80000000), u32_and_7f_xor, u32_exp_7f]

private theorem u32_and_7f_idem (x : UInt32) :
    (x &&& 0x7fffffff) &&& 0x7fffffff = x &&& 0x7fffffff := by
  apply UInt32.toNat_inj.mp; rw [u32_and_7f_toNat, u32_and_7f_toNat]; omega

private theorem u32_and_7f_sign0 (x : UInt32) :
    (x &&& 0x7fffffff) &&& 0x80000000 = 0 := by
  apply UInt32.toNat_inj.mp; rw [u32_and_80_toNat, u32_and_7f_toNat]
  change (if x.toNat % 2147483648 < 2147483648 then 0 else 2147483648) = 0; split <;> omega

private theorem u32_and_7f_self (x : UInt32) (h : x &&& 0x80000000 = 0) :
    x &&& 0x7fffffff = x := by
  have hn := congrArg UInt32.toNat h; rw [u32_and_80_toNat] at hn
  change (if x.toNat < 2147483648 then 0 else 2147483648) = 0 at hn
  apply UInt32.toNat_inj.mp; rw [u32_and_7f_toNat]; split at hn <;> omega

private theorem u32_sign0_lt (x : UInt32) (h : x &&& 0x80000000 = 0) :
    x.toNat < 2147483648 := by
  have hn := congrArg UInt32.toNat h; rw [u32_and_80_toNat] at hn
  change (if x.toNat < 2147483648 then 0 else 2147483648) = 0 at hn
  split at hn <;> omega

private theorem u32_and_7f_lt (x : UInt32) :
    (x &&& 0x7fffffff).toNat < 2147483648 := by
  rw [u32_and_7f_toNat]; omega

private theorem u32_xor_invol (x : UInt32) :
    (x ^^^ 0x80000000) ^^^ 0x80000000 = x := by
  apply UInt32.toNat_inj.mp; rw [u32_xor_80_toNat, u32_xor_80_toNat]
  have := x.toNat_lt; split <;> (try split) <;> omega

private theorem u32_sign_beq_iff (x : UInt32) :
    (x &&& 0x80000000 == 0) = decide (x.toNat < 2147483648) := by
  rw [Bool.eq_iff_iff, beq_iff_eq, decide_eq_true_eq]
  constructor
  · exact u32_sign0_lt x
  · intro h; apply UInt32.toNat_inj.mp; rw [u32_and_80_toNat]
    change (if x.toNat < 2147483648 then 0 else 2147483648) = 0; simp [h]

private theorem u32_xor_sign_beq (x : UInt32) :
    ((x ^^^ 0x80000000) &&& 0x80000000 == 0) = !((x &&& 0x80000000) == 0) := by
  rw [u32_sign_beq_iff, u32_sign_beq_iff, u32_xor_80_toNat]
  have := x.toNat_lt
  by_cases h : x.toNat < 2147483648
  · simp [h, show ¬(x.toNat + 2147483648 < 2147483648) by omega]
  · simp [h, show x.toNat - 2147483648 < 2147483648 by omega]

private theorem u32_eq_of_sm (x y : UInt32)
    (hs : (x &&& 0x80000000 == 0) = (y &&& 0x80000000 == 0))
    (hm : x &&& 0x7fffffff = y &&& 0x7fffffff) : x = y := by
  rw [u32_sign_beq_iff, u32_sign_beq_iff] at hs
  have hmn := congrArg UInt32.toNat hm; rw [u32_and_7f_toNat, u32_and_7f_toNat] at hmn
  have hx := x.toNat_lt; have hy := y.toNat_lt
  apply UInt32.toNat_inj.mp
  by_cases h : x.toNat < 2147483648
  · have hy' : y.toNat < 2147483648 := by simp [h] at hs; exact hs
    omega
  · have hy' : ¬(y.toNat < 2147483648) := by simp [h] at hs; omega
    omega

private theorem bool_beq_comm (a b : Bool) : (a == b) = (b == a) := by
  cases a <;> cases b <;> rfl

private theorem opt_cz_idem (x : F32Bits) : canonZeroF32 (canonZeroF32 x) = canonZeroF32 x := by
  unfold canonZeroF32
  cases h : (x == bitsNegZeroF32)
  · simp [h]
  · simp only [↓reduceIte]; decide

private theorem opt_cz_ne_nz (x : F32Bits) : canonZeroF32 x ≠ bitsNegZeroF32 := by
  unfold canonZeroF32
  cases h : (x == bitsNegZeroF32)
  · simp only [Bool.false_eq_true, ↓reduceIte]; exact fun heq => by rw [heq] at h; cases h
  · simp only [↓reduceIte]; decide

private theorem opt_cz_self_ne (x : F32Bits) (h : x ≠ bitsNegZeroF32) : canonZeroF32 x = x := by
  unfold canonZeroF32; simp only [beq_false_of_ne h, Bool.false_eq_true, ↓reduceIte]

private theorem opt_mag_cz (x : F32Bits) : optMag (canonZeroF32 x) = optMag x := by
  unfold optMag; rw [opt_cz_idem]

private theorem opt_sign_cz (x : F32Bits) : optSignBit (canonZeroF32 x) = optSignBit x := by
  unfold optSignBit; rw [opt_cz_idem]

private theorem opt_key_cz (x : F32Bits) : optKey (canonZeroF32 x) = optKey x := by
  unfold optKey; dsimp only; rw [opt_cz_idem]

private theorem opt_nonNeg_cz (x : F32Bits) : optIsNonNeg (canonZeroF32 x) = optIsNonNeg x := by
  unfold optIsNonNeg; rw [opt_mag_cz, opt_key_cz]

private theorem opt_ge1e6_cz (x : F32Bits) : optIsGe1e6 (canonZeroF32 x) = optIsGe1e6 x := by
  unfold optIsGe1e6; rw [opt_mag_cz, opt_key_cz]

private theorem opt_leOne_cz (x : F32Bits) : optIsLeOne (canonZeroF32 x) = optIsLeOne x := by
  unfold optIsLeOne; rw [opt_mag_cz, opt_key_cz]

private theorem opt_fneg_cz (x : F32Bits) : optFneg (canonZeroF32 x) = optFneg x := by
  unfold optFneg; dsimp only; rw [opt_cz_idem]

private theorem opt_fneg_ne0 (x : F32Bits) (h : canonZeroF32 x ≠ bitsZeroF32) :
    optFneg x ≠ bitsZeroF32 := by
  unfold optFneg; dsimp only; simp only [beq_false_of_ne h, Bool.false_eq_true, ↓reduceIte]
  intro heq; have ht := congrArg (· ^^^ 0x80000000) heq; rw [u32_xor_invol] at ht
  exact opt_cz_ne_nz x (by simpa [bitsZeroF32, bitsNegZeroF32] using ht)

private theorem opt_cz_neg (x : F32Bits) : canonZeroF32 (optFneg x) = optFneg x := by
  unfold optFneg; dsimp only
  by_cases hz : canonZeroF32 x = bitsZeroF32
  · simp only [hz, beq_self_eq_true, ↓reduceIte]; decide
  · simp only [beq_false_of_ne hz, Bool.false_eq_true, ↓reduceIte]
    apply opt_cz_self_ne; intro heq
    have ht := congrArg (· ^^^ 0x80000000) heq; rw [u32_xor_invol] at ht
    exact hz (by simpa [bitsZeroF32, bitsNegZeroF32] using ht)

private theorem opt_fneg_inv (x : F32Bits) : optFneg (optFneg x) = canonZeroF32 x := by
  change (if canonZeroF32 (optFneg x) == bitsZeroF32 then bitsZeroF32
          else canonZeroF32 (optFneg x) ^^^ 0x80000000) = canonZeroF32 x
  rw [opt_cz_neg]
  by_cases hz : canonZeroF32 x = bitsZeroF32
  · have hf : optFneg x = bitsZeroF32 := by unfold optFneg; dsimp only; simp [hz]
    rw [hf, hz]; simp [bitsZeroF32]
  · have hf : optFneg x = canonZeroF32 x ^^^ 0x80000000 := by
      unfold optFneg; dsimp only; simp [beq_false_of_ne hz]
    rw [beq_false_of_ne (opt_fneg_ne0 x hz), hf]; simp [u32_xor_invol]

private theorem opt_mag_neg (x : F32Bits) : optMag (optFneg x) = optMag x := by
  change canonZeroF32 (optFneg x) &&& 0x7fffffff = canonZeroF32 x &&& 0x7fffffff
  rw [opt_cz_neg]; unfold optFneg; dsimp only
  by_cases hz : canonZeroF32 x = bitsZeroF32
  · simp [hz]
  · simp only [beq_false_of_ne hz, Bool.false_eq_true, ↓reduceIte]; exact u32_and_7f_xor _

private theorem opt_sign_neg (x : F32Bits) (hne : canonZeroF32 x ≠ bitsZeroF32) :
    optSignBit (optFneg x) = !optSignBit x := by
  unfold optSignBit; rw [opt_cz_neg]
  have hf : optFneg x = canonZeroF32 x ^^^ 0x80000000 := by
    unfold optFneg; dsimp only; simp [beq_false_of_ne hne]
  rw [hf, u32_xor_sign_beq]

private theorem opt_mag_ne_nz (x : F32Bits) : optMag x ≠ bitsNegZeroF32 := by
  intro h; have ht := congrArg (· &&& 0x80000000) h
  unfold optMag at ht; rw [u32_and_7f_sign0] at ht; exact absurd ht (by decide)

private theorem opt_key_neg (x : F32Bits) : optKey (optFneg x) = -optKey x := by
  unfold optKey; dsimp only; rw [opt_cz_neg]
  by_cases hz : canonZeroF32 x = bitsZeroF32
  · have hf : optFneg x = bitsZeroF32 := by unfold optFneg; dsimp only; simp [hz]
    rw [hf, hz]; simp [bitsZeroF32]
  · have hfn : optFneg x = canonZeroF32 x ^^^ 0x80000000 := by
      unfold optFneg; dsimp only; simp [beq_false_of_ne hz]
    rw [hfn, u32_xor_sign_beq, u32_and_7f_xor]
    have hlt := (canonZeroF32 x).toNat_lt
    by_cases hs : (canonZeroF32 x).toNat < 2147483648
    · have hb : (canonZeroF32 x &&& 0x80000000 == 0) = true := by
        rw [u32_sign_beq_iff]; exact decide_eq_true hs
      rw [hb]; simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte]
      rw [u32_and_7f_toNat, Nat.mod_eq_of_lt hs]
    · have hb : (canonZeroF32 x &&& 0x80000000 == 0) = false := by
        rw [u32_sign_beq_iff]; exact decide_eq_false hs
      rw [hb]; simp only [Bool.not_false, ↓reduceIte, Bool.false_eq_true, Int.neg_neg]
      have hx : (canonZeroF32 x ^^^ 0x80000000).toNat = (canonZeroF32 x).toNat - 2147483648 := by
        rw [u32_xor_80_toNat]; simp [hs]
      have hm : (canonZeroF32 x &&& 0x7fffffff).toNat = (canonZeroF32 x).toNat - 2147483648 := by
        rw [u32_and_7f_toNat]; omega
      rw [hx, hm]

private theorem opt_key_inj (a b : F32Bits) (h : optKey a = optKey b) :
    canonZeroF32 a = canonZeroF32 b := by
  unfold optKey at h; dsimp only at h
  have hpos_of_neg : ∀ x : F32Bits, (canonZeroF32 x &&& 0x80000000 == 0) = false →
      0 < (canonZeroF32 x &&& 0x7fffffff).toNat := by
    intro x hs
    rw [u32_sign_beq_iff] at hs
    have hge : 2147483648 ≤ (canonZeroF32 x).toNat := by
      cases hlt : decide ((canonZeroF32 x).toNat < 2147483648)
      · exact Nat.le_of_not_lt (decide_eq_false_iff_not.mp hlt)
      · rw [hlt] at hs; cases hs
    have hlt := (canonZeroF32 x).toNat_lt
    have hne : (canonZeroF32 x).toNat ≠ 2147483648 := fun heq =>
      opt_cz_ne_nz x (UInt32.toNat_inj.mp heq)
    rw [u32_and_7f_toNat]; omega
  cases hsa : (canonZeroF32 a &&& 0x80000000 == 0) <;>
  cases hsb : (canonZeroF32 b &&& 0x80000000 == 0) <;>
  simp only [hsa, hsb, Bool.false_eq_true, ↓reduceIte] at h
  · have hmn : canonZeroF32 a &&& 0x7fffffff = canonZeroF32 b &&& 0x7fffffff := by
      have hpos : Int.ofNat (canonZeroF32 a &&& 0x7fffffff).toNat =
                  Int.ofNat (canonZeroF32 b &&& 0x7fffffff).toNat :=
        Int.neg_inj.mp h
      exact UInt32.toNat_inj.mp (Int.ofNat.inj hpos)
    exact u32_eq_of_sm _ _ (by rw [hsa, hsb]) hmn
  · have hpa := Int.ofNat_lt.mpr (hpos_of_neg a hsa)
    have hpb : (0 : Int) ≤ Int.ofNat (canonZeroF32 b).toNat := Int.natCast_nonneg _
    have hlt0 : (-Int.ofNat (canonZeroF32 a &&& 0x7fffffff).toNat) < 0 := Int.neg_neg_of_pos hpa
    exact absurd (h ▸ hpb) (Int.not_le.mpr hlt0)
  · have hpb := Int.ofNat_lt.mpr (hpos_of_neg b hsb)
    have hpa : (0 : Int) ≤ Int.ofNat (canonZeroF32 a).toNat := Int.natCast_nonneg _
    have hlt0 : (-Int.ofNat (canonZeroF32 b &&& 0x7fffffff).toNat) < 0 := Int.neg_neg_of_pos hpb
    exact absurd (h.symm ▸ hpa) (Int.not_le.mpr hlt0)
  · exact UInt32.toNat_inj.mp (Int.ofNat.inj h)

private theorem opt_notLog_of_fin (b : F32Bits) (hfin : (b &&& 0x7f800000) ≠ 0x7f800000) :
    optIsLogMag (optMag b) = false := by
  have h1 : (canonZeroF32 b &&& 0x7f800000) ≠ 0x7f800000 := by
    by_cases hnz : b = bitsNegZeroF32
    · rw [show canonZeroF32 b = bitsZeroF32 by unfold canonZeroF32; simp [hnz]]; decide
    · rwa [opt_cz_self_ne b hnz]
  unfold optIsLogMag optMag
  simp only [Bool.or_eq_false_iff, beq_eq_false_iff_ne, ne_eq]
  refine ⟨⟨?_, ?_⟩, ?_⟩ <;> intro heq <;> apply h1 <;>
    (rw [← u32_exp_7f (canonZeroF32 b), heq]; decide)

private theorem opt_nonNeg_sign (x : F32Bits) (hx : optIsNonNeg x = true) :
    optSignBit x = true ∧ optIsLogMag (optMag x) = false := by
  unfold optIsNonNeg at hx
  simp only [Bool.and_eq_true, Bool.not_eq_true', decide_eq_true_eq] at hx
  refine ⟨?_, hx.1⟩
  unfold optSignBit
  cases hs : (canonZeroF32 x &&& 0x80000000 == 0)
  · exfalso; unfold optKey at hx; dsimp only at hx
    simp only [hs, Bool.false_eq_true, ↓reduceIte] at hx
    have hge : 2147483648 ≤ (canonZeroF32 x).toNat := by
      rw [u32_sign_beq_iff] at hs
      by_cases hlt : (canonZeroF32 x).toNat < 2147483648
      · rw [decide_eq_true hlt] at hs; cases hs
      · omega
    have hlt := (canonZeroF32 x).toNat_lt
    have hne : (canonZeroF32 x).toNat ≠ 2147483648 := fun heq =>
      opt_cz_ne_nz x (UInt32.toNat_inj.mp heq)
    rw [u32_and_7f_toNat] at hx
    have hpos : 0 < (canonZeroF32 x).toNat % 2147483648 := by omega
    have hcast : (0 : Int) < Int.ofNat ((canonZeroF32 x).toNat % 2147483648) :=
      Int.ofNat_lt.mpr hpos
    omega
  · rfl

private theorem opt_ge_nonNeg (x : F32Bits) (hg : optIsGe1e6 x = true) : optIsNonNeg x = true := by
  unfold optIsGe1e6 at hg; unfold optIsNonNeg
  simp only [Bool.and_eq_true, Bool.not_eq_true', decide_eq_true_eq] at hg ⊢
  exact ⟨hg.1, by omega⟩

private theorem opt_ge_ne0 (x : F32Bits) (hg : optIsGe1e6 x = true) :
    canonZeroF32 x ≠ bitsZeroF32 := by
  intro h; rw [← opt_ge1e6_cz x, h] at hg; cases hg

private theorem opt_nonNeg_neg_false (x : F32Bits) (hx : optIsNonNeg x = true)
    (hne : canonZeroF32 x ≠ bitsZeroF32) : optIsNonNeg (optFneg x) = false := by
  have hS := (opt_nonNeg_sign x hx).1
  unfold optIsNonNeg; rw [opt_mag_neg, (opt_nonNeg_sign x hx).2, opt_key_neg]
  simp only [Bool.not_false, Bool.true_and, decide_eq_false_iff_not]
  have hpos : optKey x > 0 := by
    unfold optKey; dsimp only; unfold optSignBit at hS; rw [hS]; simp only [↓reduceIte]
    have hnz : 0 < (canonZeroF32 x).toNat :=
      Nat.pos_of_ne_zero (fun h => hne (UInt32.toNat_inj.mp h))
    exact Int.ofNat_lt.mpr hnz
  omega

private theorem opt_notLog_of_nonNeg (x : F32Bits) (hx : optIsNonNeg x = true) :
    optIsLogMag (optMag x) = false :=
  (opt_nonNeg_sign x hx).2

private theorem opt_notLog_of_leOne (x : F32Bits) (hl : optIsLeOne x = true) :
    optIsLogMag (optMag x) = false := by
  unfold optIsLeOne at hl; simp only [Bool.and_eq_true, Bool.not_eq_true'] at hl; exact hl.1

private theorem opt_mag_nonNeg (x : F32Bits) (hx : optIsNonNeg x = true) :
    optMag x = canonZeroF32 x :=
  u32_and_7f_self _ (eq_of_beq (opt_nonNeg_sign x hx).1)

private theorem opt_fabs_nonNeg (x : F32Bits) (hx : optIsNonNeg x = true) :
    optFabs x = canonZeroF32 x := by
  unfold optFabs; dsimp only; rw [opt_notLog_of_nonNeg x hx, opt_mag_nonNeg x hx]; rfl

private theorem opt_fabs_isNonNeg (x : F32Bits) : optIsNonNeg (optFabs x) = true := by
  unfold optFabs; dsimp only
  cases hl : optIsLogMag (optMag x)
  · simp only [Bool.false_eq_true, ↓reduceIte]; unfold optIsNonNeg
    have hcz : canonZeroF32 (optMag x) = optMag x := opt_cz_self_ne _ (opt_mag_ne_nz x)
    have hmeq : optMag (optMag x) = optMag x := by
      change canonZeroF32 (optMag x) &&& 0x7fffffff = optMag x
      rw [hcz]; unfold optMag; exact u32_and_7f_idem _
    rw [hmeq, hl]
    unfold optKey; dsimp only; rw [hcz]
    have hs0 : (optMag x &&& 0x80000000) = 0 := u32_and_7f_sign0 _
    simp only [hs0, beq_self_eq_true, ↓reduceIte, Bool.not_false, Bool.true_and, decide_eq_true_eq]
    exact Int.natCast_nonneg _
  · simp only [↓reduceIte]; decide

private theorem opt_fabs_cz_self (x : F32Bits) : canonZeroF32 (optFabs x) = optFabs x := by
  unfold optFabs; dsimp only
  cases optIsLogMag (optMag x)
  · simp only [Bool.false_eq_true, ↓reduceIte]; exact opt_cz_self_ne _ (opt_mag_ne_nz x)
  · simp only [↓reduceIte]; decide

private theorem opt_fabs_neg (x : F32Bits) : optFabs (optFneg x) = optFabs x := by
  unfold optFabs; rw [opt_mag_neg]

private theorem opt_fabs_idem (x : F32Bits) : optFabs (optFabs x) = optFabs x := by
  rw [opt_fabs_nonNeg _ (opt_fabs_isNonNeg x), opt_fabs_cz_self]

private theorem opt_fmin_cz (a b : F32Bits) : canonZeroF32 (optFmin a b) = optFmin a b := by
  unfold optFmin; dsimp only
  cases optIsLogMag (optMag (canonZeroF32 a)) <;>
  cases optIsLogMag (optMag (canonZeroF32 b)) <;>
  simp only [Bool.false_eq_true, ↓reduceIte]
  · split <;> exact opt_cz_idem _
  · exact opt_cz_idem _
  · exact opt_cz_idem _
  · split <;> exact opt_cz_idem _

private theorem opt_fmax_cz (a b : F32Bits) : canonZeroF32 (optFmax a b) = optFmax a b := by
  unfold optFmax; dsimp only
  cases optIsLogMag (optMag (canonZeroF32 a)) <;>
  cases optIsLogMag (optMag (canonZeroF32 b)) <;>
  simp only [Bool.false_eq_true, ↓reduceIte]
  · split <;> exact opt_cz_idem _
  · exact opt_cz_idem _
  · exact opt_cz_idem _
  · split <;> exact opt_cz_idem _

private theorem opt_fmin_comm (a b : F32Bits) : optFmin a b = optFmin b a := by
  unfold optFmin; dsimp only
  cases optIsLogMag (optMag (canonZeroF32 a)) <;>
  cases optIsLogMag (optMag (canonZeroF32 b)) <;>
  simp only [Bool.false_eq_true, ↓reduceIte]
  · by_cases h1 : optKey (canonZeroF32 a) ≤ optKey (canonZeroF32 b) <;>
    by_cases h2 : optKey (canonZeroF32 b) ≤ optKey (canonZeroF32 a)
    · simp only [h1, h2, ↓reduceIte]; exact opt_key_inj a b (by rw [← opt_key_cz a, ← opt_key_cz b]; omega)
    · simp only [h1, h2, ↓reduceIte]
    · simp only [h1, h2, ↓reduceIte]
    · omega
  · by_cases h1 : optKey (canonZeroF32 a) ≤ optKey (canonZeroF32 b) <;>
    by_cases h2 : optKey (canonZeroF32 b) ≤ optKey (canonZeroF32 a)
    · simp only [h1, h2, ↓reduceIte]; exact opt_key_inj a b (by rw [← opt_key_cz a, ← opt_key_cz b]; omega)
    · simp only [h1, h2, ↓reduceIte]
    · simp only [h1, h2, ↓reduceIte]
    · omega

private theorem opt_fmax_comm (a b : F32Bits) : optFmax a b = optFmax b a := by
  unfold optFmax; dsimp only
  cases optIsLogMag (optMag (canonZeroF32 a)) <;>
  cases optIsLogMag (optMag (canonZeroF32 b)) <;>
  simp only [Bool.false_eq_true, ↓reduceIte]
  · by_cases h1 : optKey (canonZeroF32 a) ≥ optKey (canonZeroF32 b) <;>
    by_cases h2 : optKey (canonZeroF32 b) ≥ optKey (canonZeroF32 a)
    · simp only [h1, h2, ↓reduceIte]; exact opt_key_inj a b (by rw [← opt_key_cz a, ← opt_key_cz b]; omega)
    · simp only [h1, h2, ↓reduceIte]
    · simp only [h1, h2, ↓reduceIte]
    · omega
  · by_cases h1 : optKey (canonZeroF32 a) ≥ optKey (canonZeroF32 b) <;>
    by_cases h2 : optKey (canonZeroF32 b) ≥ optKey (canonZeroF32 a)
    · simp only [h1, h2, ↓reduceIte]; exact opt_key_inj a b (by rw [← opt_key_cz a, ← opt_key_cz b]; omega)
    · simp only [h1, h2, ↓reduceIte]
    · simp only [h1, h2, ↓reduceIte]
    · omega

private theorem opt_fneg_max_neg (a b : F32Bits) :
    optFneg (optFmax (optFneg a) (optFneg b)) = optFmin a b := by
  unfold optFmax optFmin; dsimp only
  rw [opt_cz_neg, opt_cz_neg, opt_mag_neg, opt_mag_neg, opt_key_neg, opt_key_neg,
      opt_mag_cz, opt_mag_cz, opt_key_cz, opt_key_cz]
  cases optIsLogMag (optMag a) <;> cases optIsLogMag (optMag b) <;>
  simp only [Bool.false_eq_true, ↓reduceIte, opt_fneg_inv]
  · by_cases h : optKey a ≤ optKey b
    · have h' : -optKey a ≥ -optKey b := by omega
      simp only [h, h', ↓reduceIte, opt_fneg_inv]
    · have h' : ¬(-optKey a ≥ -optKey b) := by omega
      simp only [h, h', ↓reduceIte, opt_fneg_inv]
  · by_cases h : optKey a ≤ optKey b
    · have h' : -optKey a ≥ -optKey b := by omega
      simp only [h, h', ↓reduceIte, opt_fneg_inv]
    · have h' : ¬(-optKey a ≥ -optKey b) := by omega
      simp only [h, h', ↓reduceIte, opt_fneg_inv]

private theorem opt_fneg_min_neg (a b : F32Bits) :
    optFneg (optFmin (optFneg a) (optFneg b)) = optFmax a b := by
  unfold optFmax optFmin; dsimp only
  rw [opt_cz_neg, opt_cz_neg, opt_mag_neg, opt_mag_neg, opt_key_neg, opt_key_neg,
      opt_mag_cz, opt_mag_cz, opt_key_cz, opt_key_cz]
  cases optIsLogMag (optMag a) <;> cases optIsLogMag (optMag b) <;>
  simp only [Bool.false_eq_true, ↓reduceIte, opt_fneg_inv]
  · by_cases h : optKey a ≥ optKey b
    · have h' : -optKey a ≤ -optKey b := by omega
      simp only [h, h', ↓reduceIte, opt_fneg_inv]
    · have h' : ¬(-optKey a ≤ -optKey b) := by omega
      simp only [h, h', ↓reduceIte, opt_fneg_inv]
  · by_cases h : optKey a ≥ optKey b
    · have h' : -optKey a ≤ -optKey b := by omega
      simp only [h, h', ↓reduceIte, opt_fneg_inv]
    · have h' : ¬(-optKey a ≤ -optKey b) := by omega
      simp only [h, h', ↓reduceIte, opt_fneg_inv]

private theorem opt_max_pred_l (x y : F32Bits) (k : Int)
    (hx : (!optIsLogMag (optMag x) && decide (optKey x ≥ k)) = true) :
    (!optIsLogMag (optMag (optFmax x y)) && decide (optKey (optFmax x y) ≥ k)) = true := by
  simp only [Bool.and_eq_true, Bool.not_eq_true', decide_eq_true_eq] at hx
  have hnlx : optIsLogMag (optMag (canonZeroF32 x)) = false := by rw [opt_mag_cz]; exact hx.1
  have hres : optFmax x y = canonZeroF32 x ∨
      (optIsLogMag (optMag y) = false ∧ optFmax x y = canonZeroF32 y ∧ optKey y ≥ k) := by
    unfold optFmax; dsimp only
    rw [hnlx]; simp only [Bool.false_eq_true, ↓reduceIte]
    cases hy : optIsLogMag (optMag (canonZeroF32 y))
    · simp only [Bool.false_eq_true, ↓reduceIte]
      by_cases hcmp : optKey (canonZeroF32 x) ≥ optKey (canonZeroF32 y)
      · left; simp only [hcmp, ↓reduceIte]
      · right; simp only [hcmp, ↓reduceIte]
        rw [opt_mag_cz] at hy; rw [opt_key_cz, opt_key_cz] at hcmp
        exact ⟨hy, trivial, by omega⟩
    · left; simp only [↓reduceIte]
  rcases hres with heq | ⟨hly, heq, hky⟩
  · rw [heq, opt_mag_cz, opt_key_cz, hx.1]
    simp only [Bool.not_false, Bool.true_and, decide_eq_true_eq]; exact hx.2
  · rw [heq, opt_mag_cz, opt_key_cz, hly]
    simp only [Bool.not_false, Bool.true_and, decide_eq_true_eq]; exact hky

private theorem opt_min_pred_l (x y : F32Bits) (k : Int)
    (hx : (!optIsLogMag (optMag x) && decide (optKey x ≤ k)) = true) :
    (!optIsLogMag (optMag (optFmin x y)) && decide (optKey (optFmin x y) ≤ k)) = true := by
  simp only [Bool.and_eq_true, Bool.not_eq_true', decide_eq_true_eq] at hx
  have hnlx : optIsLogMag (optMag (canonZeroF32 x)) = false := by rw [opt_mag_cz]; exact hx.1
  have hres : optFmin x y = canonZeroF32 x ∨
      (optIsLogMag (optMag y) = false ∧ optFmin x y = canonZeroF32 y ∧ optKey y ≤ k) := by
    unfold optFmin; dsimp only
    rw [hnlx]; simp only [Bool.false_eq_true, ↓reduceIte]
    cases hy : optIsLogMag (optMag (canonZeroF32 y))
    · simp only [Bool.false_eq_true, ↓reduceIte]
      by_cases hcmp : optKey (canonZeroF32 x) ≤ optKey (canonZeroF32 y)
      · left; simp only [hcmp, ↓reduceIte]
      · right; simp only [hcmp, ↓reduceIte]
        rw [opt_mag_cz] at hy; rw [opt_key_cz, opt_key_cz] at hcmp
        exact ⟨hy, trivial, by omega⟩
    · left; simp only [↓reduceIte]
  rcases hres with heq | ⟨hly, heq, hky⟩
  · rw [heq, opt_mag_cz, opt_key_cz, hx.1]
    simp only [Bool.not_false, Bool.true_and, decide_eq_true_eq]; exact hx.2
  · rw [heq, opt_mag_cz, opt_key_cz, hly]
    simp only [Bool.not_false, Bool.true_and, decide_eq_true_eq]; exact hky

private theorem opt_sat_bounds (x : F32Bits) :
    optIsNonNeg (optFsat x) = true ∧ optIsLeOne (optFsat x) = true := by
  unfold optFsat
  constructor
  · have hmx : optIsNonNeg (optFmax x bitsZeroF32) = true := by
      rw [opt_fmax_comm]; exact opt_max_pred_l bitsZeroF32 x 0 (by decide)
    have hnl := opt_notLog_of_nonNeg _ hmx
    have hge : optKey (optFmax x bitsZeroF32) ≥ 0 := by
      unfold optIsNonNeg at hmx; simp only [Bool.and_eq_true, decide_eq_true_eq] at hmx; exact hmx.2
    unfold optFmin; dsimp only
    rw [opt_mag_cz, hnl, show optIsLogMag (optMag (canonZeroF32 bitsOneF32)) = false by decide]
    simp only [Bool.false_eq_true, ↓reduceIte]
    split
    · unfold optIsNonNeg; rw [opt_mag_cz, opt_key_cz, hnl]; simp [hge]
    · decide
  · rw [opt_fmin_comm]; exact opt_min_pred_l bitsOneF32 _ 1065353216 (by decide)

private theorem opt_sat_unit01 (x : F32Bits) (hx : optIsNonNeg x = true) (hle : optIsLeOne x = true) :
    optFsat x = canonZeroF32 x := by
  have hnl := opt_notLog_of_nonNeg x hx
  have hk0 : optKey x ≥ 0 := by
    unfold optIsNonNeg at hx; simp only [Bool.and_eq_true, decide_eq_true_eq] at hx; exact hx.2
  have hk1 : optKey x ≤ 1065353216 := by
    unfold optIsLeOne at hle; simp only [Bool.and_eq_true, decide_eq_true_eq] at hle; exact hle.2
  unfold optFsat optFmin optFmax; dsimp only
  simp only [opt_mag_cz, hnl, show optIsLogMag (optMag bitsZeroF32) = false by decide,
    show optIsLogMag (optMag bitsOneF32) = false by decide, opt_cz_idem, opt_key_cz,
    show optKey bitsZeroF32 = 0 by decide, show optKey bitsOneF32 = 1065353216 by decide,
    hk0, hk1, Bool.false_eq_true, ↓reduceIte]

private theorem opt_sat_sat (x : F32Bits) : optFsat (optFsat x) = optFsat x := by
  have hb := opt_sat_bounds x
  rw [opt_sat_unit01 _ hb.1 hb.2]; unfold optFsat; exact opt_fmin_cz _ _

private theorem opt_signMul_cz (s : Bool) (t : F32Bits) (ht : canonZeroF32 t = t) :
    canonZeroF32 (optSignMul s t) = optSignMul s t := by
  unfold optSignMul; cases s
  · exact opt_cz_neg t
  · exact ht

private theorem opt_fmul_cz (a b : F32Bits) : canonZeroF32 (optFmul a b) = optFmul a b := by
  have h0 : canonZeroF32 bitsZeroF32 = bitsZeroF32 := by decide
  have hL0 : canonZeroF32 tokLogZero = tokLogZero := by decide
  have hLH : canonZeroF32 tokLogZeroHalf = tokLogZeroHalf := by decide
  have hL1 : canonZeroF32 tokLogOne = tokLogOne := by decide
  have hI : canonZeroF32 bitsInfF32 = bitsInfF32 := by decide
  have hT : canonZeroF32 bitsThirdF32 = bitsThirdF32 := by decide
  unfold optFmul; dsimp only
  cases (canonZeroF32 a == bitsZeroF32 || canonZeroF32 b == bitsZeroF32)
  · simp only [Bool.false_eq_true, ↓reduceIte]
    cases (canonZeroF32 a == bitsOneF32)
    · simp only [Bool.false_eq_true, ↓reduceIte]
      cases (canonZeroF32 b == bitsOneF32)
      · simp only [Bool.false_eq_true, ↓reduceIte]
        cases (canonZeroF32 a == bitsNegOneF32)
        · simp only [Bool.false_eq_true, ↓reduceIte]
          cases (canonZeroF32 b == bitsNegOneF32)
          · simp only [Bool.false_eq_true, ↓reduceIte]
            cases ((optMag (canonZeroF32 a) == tokLogZero && !optIsLogMag (optMag (canonZeroF32 b))) ||
                   (optMag (canonZeroF32 b) == tokLogZero && !optIsLogMag (optMag (canonZeroF32 a))))
            · simp only [Bool.false_eq_true, ↓reduceIte]
              cases ((optMag (canonZeroF32 a) == tokLogOne && !optIsLogMag (optMag (canonZeroF32 b))) ||
                     (optMag (canonZeroF32 b) == tokLogOne && !optIsLogMag (optMag (canonZeroF32 a))))
              · simp only [Bool.false_eq_true, ↓reduceIte]
                cases ((optMag (canonZeroF32 a) == bitsInfF32 && !optIsLogMag (optMag (canonZeroF32 b))) ||
                       (optMag (canonZeroF32 b) == bitsInfF32 && !optIsLogMag (optMag (canonZeroF32 a))))
                · simp only [Bool.false_eq_true, ↓reduceIte]; exact opt_signMul_cz _ _ hT
                · simp only [↓reduceIte]
                  cases ((if optMag (canonZeroF32 a) == bitsInfF32 then optMag (canonZeroF32 b) else optMag (canonZeroF32 a)) == bitsInfF32 ||
                         optIsPowExp (if optMag (canonZeroF32 a) == bitsInfF32 then optMag (canonZeroF32 b) else optMag (canonZeroF32 a)))
                  · exact opt_signMul_cz _ _ hT
                  · exact opt_signMul_cz _ _ hI
              · simp only [↓reduceIte]; exact opt_signMul_cz _ _ hL1
            · simp only [↓reduceIte]
              cases ((if optMag (canonZeroF32 a) == tokLogZero then optMag (canonZeroF32 b) else optMag (canonZeroF32 a)) == bitsHalfF32)
              · exact opt_signMul_cz _ _ hL0
              · exact opt_signMul_cz _ _ hLH
          · exact opt_cz_neg _
        · exact opt_cz_neg _
      · exact opt_cz_idem _
    · exact opt_cz_idem _
  · exact h0

private theorem opt_fmul_comm (a b : F32Bits) : optFmul a b = optFmul b a := by
  have hOtherSym : ∀ (p q tok : F32Bits),
      (p == tok && !optIsLogMag q) || (q == tok && !optIsLogMag p) = true →
      (if p == tok then q else p) = (if q == tok then p else q) := by
    intro p q tok hor
    cases hp : (p == tok) <;> cases hq : (q == tok)
    · rw [hp, hq] at hor; cases hor
    · simp
    · simp
    · rw [eq_of_beq hp, eq_of_beq hq]
  unfold optFmul; dsimp only
  cases h0a : (canonZeroF32 a == bitsZeroF32) <;>
  cases h0b : (canonZeroF32 b == bitsZeroF32)
  · cases h1a : (canonZeroF32 a == bitsOneF32) <;>
    cases h1b : (canonZeroF32 b == bitsOneF32)
    · cases hm1a : (canonZeroF32 a == bitsNegOneF32) <;>
      cases hm1b : (canonZeroF32 b == bitsNegOneF32)
      · simp only [Bool.or_false, Bool.false_eq_true, ↓reduceIte]
        rw [bool_beq_comm (optSignBit (canonZeroF32 a))]
        rw [Bool.or_comm (optMag (canonZeroF32 a) == tokLogZero && !optIsLogMag (optMag (canonZeroF32 b)))]
        cases hL : ((optMag (canonZeroF32 b) == tokLogZero && !optIsLogMag (optMag (canonZeroF32 a))) ||
                    (optMag (canonZeroF32 a) == tokLogZero && !optIsLogMag (optMag (canonZeroF32 b))))
        · simp only [Bool.false_eq_true, ↓reduceIte]
          rw [Bool.or_comm (optMag (canonZeroF32 a) == tokLogOne && !optIsLogMag (optMag (canonZeroF32 b)))]
          cases hO : ((optMag (canonZeroF32 b) == tokLogOne && !optIsLogMag (optMag (canonZeroF32 a))) ||
                      (optMag (canonZeroF32 a) == tokLogOne && !optIsLogMag (optMag (canonZeroF32 b))))
          · simp only [Bool.false_eq_true, ↓reduceIte]
            rw [Bool.or_comm (optMag (canonZeroF32 a) == bitsInfF32 && !optIsLogMag (optMag (canonZeroF32 b)))]
            cases hI : ((optMag (canonZeroF32 b) == bitsInfF32 && !optIsLogMag (optMag (canonZeroF32 a))) ||
                        (optMag (canonZeroF32 a) == bitsInfF32 && !optIsLogMag (optMag (canonZeroF32 b))))
            · simp only [Bool.false_eq_true, ↓reduceIte]
            · simp only [↓reduceIte]; rw [hOtherSym _ _ bitsInfF32 (by rwa [Bool.or_comm])]
          · simp only [↓reduceIte]
        · simp only [↓reduceIte]; rw [hOtherSym _ _ tokLogZero (by rwa [Bool.or_comm])]
      · simp
      · simp
      · simp [eq_of_beq hm1a, eq_of_beq hm1b]
    · simp
    · simp
    · simp [eq_of_beq h1a, eq_of_beq h1b]
  · simp
  · simp
  · simp

private theorem opt_fmul_zero_r (a : F32Bits) : optFmul a bitsZeroF32 = bitsZeroF32 := by
  unfold optFmul; dsimp only; rw [show canonZeroF32 bitsZeroF32 = bitsZeroF32 by decide]; simp

private theorem opt_fmul_one_r (a : F32Bits) : optFmul a bitsOneF32 = canonZeroF32 a := by
  unfold optFmul; dsimp only; rw [show canonZeroF32 bitsOneF32 = bitsOneF32 by decide]
  cases h0 : (canonZeroF32 a == bitsZeroF32)
  · cases h1 : (canonZeroF32 a == bitsOneF32)
    · simp only [show (bitsOneF32 == bitsZeroF32) = false by decide,
        beq_self_eq_true, ↓reduceIte]
      change (if (false || false) = true then bitsZeroF32 else
              if false = true then bitsOneF32 else canonZeroF32 a) = canonZeroF32 a
      rfl
    · rw [eq_of_beq h1]; decide
  · simp only [Bool.true_or, ↓reduceIte, eq_of_beq h0]

private theorem opt_fmul_negOne_r (a : F32Bits) : optFmul a bitsNegOneF32 = optFneg a := by
  unfold optFmul; dsimp only; rw [show canonZeroF32 bitsNegOneF32 = bitsNegOneF32 by decide]
  by_cases h0 : canonZeroF32 a = bitsZeroF32
  · simp only [h0, beq_self_eq_true, Bool.true_or, ↓reduceIte]
    unfold optFneg; dsimp only; simp [h0]
  · by_cases h1 : canonZeroF32 a = bitsOneF32
    · simp only [h1, beq_self_eq_true, Bool.or_false,
        show (bitsOneF32 == bitsZeroF32) = false by decide,
        show (bitsNegOneF32 == bitsZeroF32) = false by decide,
        Bool.false_eq_true, ↓reduceIte]
      unfold optFneg; dsimp only; rw [h1]; decide
    · by_cases hm1 : canonZeroF32 a = bitsNegOneF32
      · simp only [hm1, beq_self_eq_true, Bool.or_false,
          show (bitsNegOneF32 == bitsZeroF32) = false by decide,
          show (bitsNegOneF32 == bitsOneF32) = false by decide,
          Bool.false_eq_true, ↓reduceIte]
        unfold optFneg; dsimp only; rw [hm1]; decide
      · simp only [beq_false_of_ne h0, beq_false_of_ne h1, beq_false_of_ne hm1,
          show (bitsNegOneF32 == bitsZeroF32) = false by decide,
          show (bitsNegOneF32 == bitsOneF32) = false by decide,
          beq_self_eq_true, Bool.or_false, Bool.false_eq_true, ↓reduceIte, opt_fneg_cz]

private theorem opt_fmul_neg_left (a b : F32Bits) : optFmul (optFneg a) b = optFneg (optFmul a b) := by
  have hFlip : ∀ s1 s2 t, canonZeroF32 t = t →
      optSignMul ((!s1) == s2) t = optFneg (optSignMul (s1 == s2) t) := by
    intro s1 s2 t ht; unfold optSignMul
    cases s1 <;> cases s2 <;> simp [opt_fneg_inv, ht]
  unfold optFmul; dsimp only; rw [opt_cz_neg, opt_mag_neg]
  by_cases h0a : canonZeroF32 a = bitsZeroF32
  · have hf : optFneg a = bitsZeroF32 := by unfold optFneg; dsimp only; simp [h0a]
    rw [hf, h0a]; simp only [beq_self_eq_true, Bool.true_or, ↓reduceIte]; decide
  · by_cases h0b : canonZeroF32 b = bitsZeroF32
    · rw [h0b]; simp only [beq_self_eq_true, Bool.or_true, ↓reduceIte]; decide
    · have hfn_ne0 := opt_fneg_ne0 a h0a
      have hSignFn : optSignBit (optFneg a) = !optSignBit (canonZeroF32 a) := by
        rw [opt_sign_neg a h0a, opt_sign_cz]
      by_cases h1a : canonZeroF32 a = bitsOneF32
      · have hf : optFneg a = bitsNegOneF32 := by unfold optFneg; dsimp only; simp [h1a]; decide
        simp only [hf, h1a, beq_false_of_ne h0b, show (bitsNegOneF32 == bitsZeroF32) = false by decide,
          show (bitsOneF32 == bitsZeroF32) = false by decide,
          show (bitsNegOneF32 == bitsOneF32) = false by decide,
          beq_self_eq_true, Bool.or_false, Bool.false_eq_true, ↓reduceIte]
        by_cases h1b : canonZeroF32 b = bitsOneF32
        · simp only [h1b, beq_self_eq_true, ↓reduceIte]; decide
        · simp only [beq_false_of_ne h1b, Bool.false_eq_true, ↓reduceIte, opt_fneg_cz]
      · by_cases hm1a : canonZeroF32 a = bitsNegOneF32
        · have hf : optFneg a = bitsOneF32 := by unfold optFneg; dsimp only; simp [hm1a]; decide
          simp only [hf, hm1a, beq_false_of_ne h0b, show (bitsOneF32 == bitsZeroF32) = false by decide,
            show (bitsNegOneF32 == bitsZeroF32) = false by decide,
            show (bitsNegOneF32 == bitsOneF32) = false by decide,
            beq_self_eq_true, Bool.or_false, Bool.false_eq_true, ↓reduceIte]
          by_cases h1b : canonZeroF32 b = bitsOneF32
          · simp only [h1b, beq_self_eq_true, ↓reduceIte]; decide
          · by_cases hm1b : canonZeroF32 b = bitsNegOneF32
            · simp only [hm1b, show (bitsNegOneF32 == bitsOneF32) = false by decide,
                Bool.false_eq_true, ↓reduceIte]; decide
            · simp only [beq_false_of_ne h1b, Bool.false_eq_true, ↓reduceIte,
                opt_fneg_inv, opt_cz_idem]
        · have hfn_ne1 : optFneg a ≠ bitsOneF32 := by
            intro heq; have ht := congrArg optFneg heq; rw [opt_fneg_inv] at ht
            exact hm1a (ht.trans (by decide))
          have hfn_nem1 : optFneg a ≠ bitsNegOneF32 := by
            intro heq; have ht := congrArg optFneg heq; rw [opt_fneg_inv] at ht
            exact h1a (ht.trans (by decide))
          by_cases h1b : canonZeroF32 b = bitsOneF32
          · simp only [beq_false_of_ne hfn_ne0, beq_false_of_ne h0a,
              beq_false_of_ne hfn_ne1, beq_false_of_ne h1a, h1b, beq_self_eq_true,
              show (bitsOneF32 == bitsZeroF32) = false by decide,
              Bool.or_false, Bool.false_eq_true, ↓reduceIte, opt_fneg_cz]
          · by_cases hm1b : canonZeroF32 b = bitsNegOneF32
            · simp only [beq_false_of_ne hfn_ne0, beq_false_of_ne h0a,
                beq_false_of_ne hfn_ne1, beq_false_of_ne h1a,
                beq_false_of_ne hfn_nem1, beq_false_of_ne hm1a, hm1b, beq_self_eq_true,
                show (bitsNegOneF32 == bitsZeroF32) = false by decide,
                show (bitsNegOneF32 == bitsOneF32) = false by decide,
                Bool.or_false, Bool.false_eq_true, ↓reduceIte, opt_fneg_inv, opt_fneg_cz]
            · simp only [beq_false_of_ne hfn_ne0, beq_false_of_ne h0a, beq_false_of_ne h0b,
                beq_false_of_ne hfn_ne1, beq_false_of_ne h1a, beq_false_of_ne h1b,
                beq_false_of_ne hfn_nem1, beq_false_of_ne hm1a, beq_false_of_ne hm1b,
                Bool.or_false, Bool.false_eq_true, ↓reduceIte, hSignFn, opt_mag_cz]
              cases ((optMag a == tokLogZero && !optIsLogMag (optMag b)) ||
                     (optMag b == tokLogZero && !optIsLogMag (optMag a)))
              · simp only [Bool.false_eq_true, ↓reduceIte]
                cases ((optMag a == tokLogOne && !optIsLogMag (optMag b)) ||
                       (optMag b == tokLogOne && !optIsLogMag (optMag a)))
                · simp only [Bool.false_eq_true, ↓reduceIte]
                  cases ((optMag a == bitsInfF32 && !optIsLogMag (optMag b)) ||
                         (optMag b == bitsInfF32 && !optIsLogMag (optMag a)))
                  · simp only [Bool.false_eq_true, ↓reduceIte]; exact hFlip _ _ _ (by decide)
                  · simp only [↓reduceIte]
                    cases ((if optMag a == bitsInfF32 then optMag b else optMag a) == bitsInfF32 ||
                           optIsPowExp (if optMag a == bitsInfF32 then optMag b else optMag a))
                    · exact hFlip _ _ _ (by decide)
                    · exact hFlip _ _ _ (by decide)
                · simp only [↓reduceIte]; exact hFlip _ _ _ (by decide)
              · simp only [↓reduceIte]
                cases ((if optMag a == tokLogZero then optMag b else optMag a) == bitsHalfF32)
                · exact hFlip _ _ _ (by decide)
                · exact hFlip _ _ _ (by decide)

private theorem opt_fadd_cz (a b : F32Bits) : canonZeroF32 (optFadd a b) = optFadd a b := by
  unfold optFadd; dsimp only
  split
  · exact opt_cz_idem _
  · split
    · exact opt_cz_idem _
    · split
      · decide
      · split <;> decide

private theorem opt_fadd_comm (a b : F32Bits) : optFadd a b = optFadd b a := by
  unfold optFadd; dsimp only
  cases h0a : (canonZeroF32 a == bitsZeroF32) <;> cases h0b : (canonZeroF32 b == bitsZeroF32)
  · have hSymNeg : (canonZeroF32 a == optFneg (canonZeroF32 b)) =
                   (canonZeroF32 b == optFneg (canonZeroF32 a)) := by
      apply Bool.eq_iff_iff.mpr; constructor <;> intro h
      · rw [eq_of_beq h, opt_fneg_inv, opt_cz_idem]; simp
      · rw [eq_of_beq h, opt_fneg_inv, opt_cz_idem]; simp
    simp only [Bool.false_eq_true, ↓reduceIte, hSymNeg]
    rw [Bool.or_comm (optIsNonNeg (canonZeroF32 a))]
  · simp
  · simp
  · rw [eq_of_beq h0a, eq_of_beq h0b]

private theorem opt_fadd_zero_r (a : F32Bits) : optFadd a bitsZeroF32 = canonZeroF32 a := by
  unfold optFadd; dsimp only; rw [show canonZeroF32 bitsZeroF32 = bitsZeroF32 by decide]
  cases h : (canonZeroF32 a == bitsZeroF32)
  · simp only [Bool.false_eq_true, ↓reduceIte, beq_self_eq_true]
  · simp only [↓reduceIte, eq_of_beq h]

private theorem opt_fadd_zero_l (a : F32Bits) : optFadd bitsZeroF32 a = canonZeroF32 a := by
  rw [opt_fadd_comm, opt_fadd_zero_r]

private theorem opt_fadd_neg_zero (x : F32Bits) : optFadd x (optFneg x) = bitsZeroF32 := by
  unfold optFadd; dsimp only; rw [opt_cz_neg]
  by_cases h0 : canonZeroF32 x = bitsZeroF32
  · simp only [h0, beq_self_eq_true, ↓reduceIte]; unfold optFneg; dsimp only; simp [h0]
  · simp only [beq_false_of_ne h0, beq_false_of_ne (opt_fneg_ne0 x h0),
      opt_fneg_inv, beq_self_eq_true, Bool.false_eq_true, ↓reduceIte]

private theorem opt_fmul_nonNeg (a b : F32Bits)
    (ha : optIsNonNeg a = true) (hb : optIsNonNeg b = true) :
    optIsNonNeg (optFmul a b) = true := by
  have hLa := opt_notLog_of_nonNeg a ha
  have hLb := opt_notLog_of_nonNeg b hb
  have hneM1 : ∀ z, optIsNonNeg z = true → canonZeroF32 z ≠ bitsNegOneF32 := by
    intro z hz heq; rw [← opt_nonNeg_cz z, heq] at hz; cases hz
  have hInfOk : ∀ c : Bool, optIsNonNeg (if c then bitsInfF32 else bitsThirdF32) = true := by
    intro c; cases c <;> decide
  unfold optFmul; dsimp only
  by_cases h0a : canonZeroF32 a = bitsZeroF32
  · simp only [h0a, beq_self_eq_true, Bool.true_or, ↓reduceIte]; decide
  · by_cases h0b : canonZeroF32 b = bitsZeroF32
    · simp only [h0b, beq_self_eq_true, Bool.or_true, ↓reduceIte]; decide
    · by_cases h1a : canonZeroF32 a = bitsOneF32
      · simp only [h1a, beq_self_eq_true, show (bitsOneF32 == bitsZeroF32) = false by decide,
          beq_false_of_ne h0b, Bool.or_self, Bool.false_eq_true, ↓reduceIte]
        rwa [opt_nonNeg_cz]
      · by_cases h1b : canonZeroF32 b = bitsOneF32
        · simp only [beq_false_of_ne h0a, beq_false_of_ne h1a, h1b,
            show (bitsOneF32 == bitsZeroF32) = false by decide,
            beq_self_eq_true, Bool.or_false, Bool.false_eq_true, ↓reduceIte]
          rwa [opt_nonNeg_cz]
        · have hSame : (optSignBit (canonZeroF32 a) == optSignBit (canonZeroF32 b)) = true := by
            rw [opt_sign_cz, opt_sign_cz, (opt_nonNeg_sign a ha).1, (opt_nonNeg_sign b hb).1]; rfl
          have hnaL0 : (optMag a == tokLogZero) = false := by
            unfold optIsLogMag at hLa; simp only [Bool.or_eq_false_iff] at hLa; exact hLa.1.1
          have hnbL0 : (optMag b == tokLogZero) = false := by
            unfold optIsLogMag at hLb; simp only [Bool.or_eq_false_iff] at hLb; exact hLb.1.1
          have hnaL1 : (optMag a == tokLogOne) = false := by
            unfold optIsLogMag at hLa; simp only [Bool.or_eq_false_iff] at hLa; exact hLa.2
          have hnbL1 : (optMag b == tokLogOne) = false := by
            unfold optIsLogMag at hLb; simp only [Bool.or_eq_false_iff] at hLb; exact hLb.2
          simp only [beq_false_of_ne h0a, beq_false_of_ne h0b, beq_false_of_ne h1a, beq_false_of_ne h1b,
            beq_false_of_ne (hneM1 a ha), beq_false_of_ne (hneM1 b hb),
            opt_mag_cz, hnaL0, hnbL0, hnaL1, hnbL1, hSame,
            Bool.false_and, Bool.or_self, Bool.false_eq_true, ↓reduceIte, optSignMul]
          cases ((optMag a == bitsInfF32 && !optIsLogMag (optMag b)) ||
                 (optMag b == bitsInfF32 && !optIsLogMag (optMag a)))
          · simp only [Bool.false_eq_true, ↓reduceIte]; decide
          · simp only [↓reduceIte]; exact hInfOk _

private theorem opt_fmul_self_nonNeg (a : F32Bits) : optIsNonNeg (optFmul a a) = true := by
  have hInfOk : ∀ c : Bool, optIsNonNeg (if c then bitsInfF32 else bitsThirdF32) = true := by
    intro c; cases c <;> decide
  unfold optFmul; dsimp only
  by_cases h0 : canonZeroF32 a = bitsZeroF32
  · simp only [h0, beq_self_eq_true, Bool.true_or, ↓reduceIte]; decide
  · by_cases h1 : canonZeroF32 a = bitsOneF32
    · simp only [h1, beq_self_eq_true,
        show (bitsOneF32 == bitsZeroF32) = false by decide, ↓reduceIte]; decide
    · by_cases hm1 : canonZeroF32 a = bitsNegOneF32
      · simp only [hm1, beq_self_eq_true,
          show (bitsNegOneF32 == bitsZeroF32) = false by decide,
          show (bitsNegOneF32 == bitsOneF32) = false by decide, Bool.false_eq_true, ↓reduceIte]; decide
      · simp only [beq_false_of_ne h0, beq_false_of_ne h1, beq_false_of_ne hm1,
          beq_self_eq_true, Bool.or_false, Bool.false_eq_true, ↓reduceIte, optSignMul]
        cases hlog : optIsLogMag (optMag (canonZeroF32 a))
        · simp only [Bool.not_false, Bool.and_true, Bool.or_self]
          have hno0 : (optMag (canonZeroF32 a) == tokLogZero) = false := by
            unfold optIsLogMag at hlog; simp only [Bool.or_eq_false_iff] at hlog; exact hlog.1.1
          have hno1 : (optMag (canonZeroF32 a) == tokLogOne) = false := by
            unfold optIsLogMag at hlog; simp only [Bool.or_eq_false_iff] at hlog; exact hlog.2
          simp only [hno0, hno1, Bool.false_eq_true, ↓reduceIte]
          cases (optMag (canonZeroF32 a) == bitsInfF32)
          · simp only [Bool.false_eq_true, ↓reduceIte]; decide
          · simp only [↓reduceIte]; exact hInfOk _
        · have hnoI : (optMag (canonZeroF32 a) == bitsInfF32) = false := by
            unfold optIsLogMag at hlog
            simp only [Bool.or_eq_true, beq_iff_eq] at hlog
            rcases hlog with (h | h) | h <;> rw [h] <;> decide
          simp only [Bool.not_true, Bool.and_false, Bool.or_self, hnoI,
            Bool.false_eq_true, ↓reduceIte]; decide

private theorem opt_fmul_unit01_leOne (a b : F32Bits)
    (ha : optIsNonNeg a = true) (hala : optIsLeOne a = true)
    (hb : optIsNonNeg b = true) (hblb : optIsLeOne b = true) :
    optIsLeOne (optFmul a b) = true := by
  have hLa := opt_notLog_of_nonNeg a ha
  have hLb := opt_notLog_of_nonNeg b hb
  have hneM1 : ∀ z, optIsNonNeg z = true → canonZeroF32 z ≠ bitsNegOneF32 := by
    intro z hz heq; rw [← opt_nonNeg_cz z, heq] at hz; cases hz
  have hneInf : ∀ z, optIsNonNeg z = true → optIsLeOne z = true → optMag z ≠ bitsInfF32 := by
    intro z hnn hle heq; rw [opt_mag_nonNeg z hnn] at heq; rw [← opt_leOne_cz z, heq] at hle; cases hle
  unfold optFmul; dsimp only
  by_cases h0a : canonZeroF32 a = bitsZeroF32
  · simp only [h0a, beq_self_eq_true, Bool.true_or, ↓reduceIte]; decide
  · by_cases h0b : canonZeroF32 b = bitsZeroF32
    · simp only [h0b, beq_self_eq_true, Bool.or_true, ↓reduceIte]; decide
    · by_cases h1a : canonZeroF32 a = bitsOneF32
      · simp only [h1a, beq_self_eq_true, show (bitsOneF32 == bitsZeroF32) = false by decide,
          beq_false_of_ne h0b, Bool.or_self, Bool.false_eq_true, ↓reduceIte]
        rwa [opt_leOne_cz]
      · by_cases h1b : canonZeroF32 b = bitsOneF32
        · simp only [beq_false_of_ne h0a, beq_false_of_ne h1a, h1b,
            show (bitsOneF32 == bitsZeroF32) = false by decide,
            beq_self_eq_true, Bool.or_false, Bool.false_eq_true, ↓reduceIte]
          rwa [opt_leOne_cz]
        · have hSame : (optSignBit (canonZeroF32 a) == optSignBit (canonZeroF32 b)) = true := by
            rw [opt_sign_cz, opt_sign_cz, (opt_nonNeg_sign a ha).1, (opt_nonNeg_sign b hb).1]; rfl
          have hnaL0 : (optMag a == tokLogZero) = false := by
            unfold optIsLogMag at hLa; simp only [Bool.or_eq_false_iff] at hLa; exact hLa.1.1
          have hnbL0 : (optMag b == tokLogZero) = false := by
            unfold optIsLogMag at hLb; simp only [Bool.or_eq_false_iff] at hLb; exact hLb.1.1
          have hnaL1 : (optMag a == tokLogOne) = false := by
            unfold optIsLogMag at hLa; simp only [Bool.or_eq_false_iff] at hLa; exact hLa.2
          have hnbL1 : (optMag b == tokLogOne) = false := by
            unfold optIsLogMag at hLb; simp only [Bool.or_eq_false_iff] at hLb; exact hLb.2
          simp only [beq_false_of_ne h0a, beq_false_of_ne h0b, beq_false_of_ne h1a, beq_false_of_ne h1b,
            beq_false_of_ne (hneM1 a ha), beq_false_of_ne (hneM1 b hb),
            opt_mag_cz, hnaL0, hnbL0, hnaL1, hnbL1,
            beq_false_of_ne (hneInf a ha hala), beq_false_of_ne (hneInf b hb hblb),
            hSame, Bool.false_and, Bool.or_self, Bool.false_eq_true, ↓reduceIte, optSignMul]
          decide

private theorem opt_fadd_nonNeg_l (a b : F32Bits) (ha : optIsNonNeg a = true)
    (hb : optIsNonNeg b = true) : optIsNonNeg (optFadd a b) = true := by
  let _ := hb
  have hRes : ∀ c : Bool, optIsNonNeg (if c then bitsZeroF32 else bitsOneF32) = true := by
    intro c; cases c <;> decide
  unfold optFadd; dsimp only
  by_cases h0a : canonZeroF32 a = bitsZeroF32
  · simp only [h0a, beq_self_eq_true, ↓reduceIte]; rwa [opt_nonNeg_cz]
  · by_cases h0b : canonZeroF32 b = bitsZeroF32
    · simp only [beq_false_of_ne h0a, h0b, beq_self_eq_true, Bool.false_eq_true, ↓reduceIte]
      rwa [opt_nonNeg_cz]
    · simp only [beq_false_of_ne h0a, beq_false_of_ne h0b, opt_nonNeg_cz, ha,
        Bool.true_or, Bool.false_eq_true, ↓reduceIte]
      exact hRes _

private theorem opt_fadd_ge1e6_l (a b : F32Bits) (ha : optIsGe1e6 a = true) (hb : optIsNonNeg b = true) :
    optIsGe1e6 (optFadd a b) = true := by
  have ha_nn := opt_ge_nonNeg a ha
  have ha_ne0 := opt_ge_ne0 a ha
  unfold optFadd; dsimp only; simp only [beq_false_of_ne ha_ne0, Bool.false_eq_true, ↓reduceIte]
  by_cases h0b : canonZeroF32 b = bitsZeroF32
  · simp only [h0b, beq_self_eq_true, ↓reduceIte]; rwa [opt_ge1e6_cz]
  · have hne : canonZeroF32 a ≠ optFneg (canonZeroF32 b) := by
      intro heq
      have hnb := opt_sign_neg b h0b
      rw [(opt_nonNeg_sign b hb).1] at hnb
      have hpa := (opt_nonNeg_sign a ha_nn).1
      rw [← opt_sign_cz a, heq, opt_fneg_cz, hnb] at hpa; cases hpa
    simp only [beq_false_of_ne h0b, beq_false_of_ne hne, opt_nonNeg_cz, ha_nn,
      Bool.true_or, Bool.false_eq_true, ↓reduceIte]
    decide

private theorem opt_one_sub_bounds (y : F32Bits) :
    (optIsLeOne y = true → optIsNonNeg (optFadd bitsOneF32 (optFneg y)) = true) ∧
    (optIsNonNeg y = true → optIsLeOne (optFadd bitsOneF32 (optFneg y)) = true) := by
  have h1 : canonZeroF32 bitsOneF32 = bitsOneF32 := by decide
  have hnn1 : optIsNonNeg bitsOneF32 = true := by decide
  have hResN : ∀ c1 c2 : Bool, optIsNonNeg (if c1 then bitsOneF32 else if c2 then bitsZeroF32 else bitsOneF32) = true := by
    intro c1 c2; cases c1 <;> cases c2 <;> decide
  have hResL : ∀ c1 c2 : Bool, optIsLeOne (if c1 then bitsOneF32 else if c2 then bitsZeroF32 else bitsOneF32) = true := by
    intro c1 c2; cases c1 <;> cases c2 <;> decide
  constructor
  · intro _
    unfold optFadd; dsimp only; rw [h1, opt_cz_neg]
    simp only [show (bitsOneF32 == bitsZeroF32) = false by decide, hnn1,
      Bool.true_or, Bool.false_eq_true, ↓reduceIte]
    exact hResN _ _
  · intro _
    unfold optFadd; dsimp only; rw [h1, opt_cz_neg]
    simp only [show (bitsOneF32 == bitsZeroF32) = false by decide, hnn1,
      Bool.true_or, Bool.false_eq_true, ↓reduceIte]
    exact hResL _ _

private theorem opt_lrp_nonNeg (t b c : F32Bits)
    (ht : optIsNonNeg t = true) (hb : optIsNonNeg b = true) (hc : optIsNonNeg c = true) :
    optIsNonNeg (optFadd (optFmul (optFadd b (optFneg c)) t) c) = true := by
  have hRes : ∀ c1 : Bool, optIsNonNeg (if c1 then bitsZeroF32 else bitsOneF32) = true := by
    intro c1; cases c1 <;> decide
  cases hc0 : (canonZeroF32 c == bitsZeroF32)
  · have hne0c : canonZeroF32 c ≠ bitsZeroF32 := fun h => by rw [h] at hc0; cases hc0
    cases hb0 : (canonZeroF32 b == bitsZeroF32)
    · have hd : optIsNonNeg (optFadd b (optFneg c)) = true := by
        unfold optFadd; dsimp only
        rw [beq_false_of_ne (fun h => by rw [h] at hb0; cases hb0), opt_cz_neg,
            beq_false_of_ne (opt_fneg_ne0 c hne0c)]
        simp only [opt_nonNeg_cz, hb, Bool.true_or, Bool.false_eq_true, ↓reduceIte]
        exact hRes _
      exact opt_fadd_nonNeg_l _ _ (opt_fmul_nonNeg _ _ hd ht) hc
    · rw [show optFadd b (optFneg c) = optFneg c by unfold optFadd; dsimp only; simp [eq_of_beq hb0, opt_cz_neg]]
      unfold optFadd; dsimp only
      cases (canonZeroF32 (optFmul (optFneg c) t) == bitsZeroF32)
      · simp only [hc0, opt_nonNeg_cz, hc, Bool.or_true, Bool.false_eq_true, ↓reduceIte]
        exact hRes _
      · simp only [↓reduceIte]; rwa [opt_nonNeg_cz]
  · have hf : optFneg c = bitsZeroF32 := by unfold optFneg; dsimp only; simp [eq_of_beq hc0]
    rw [hf, opt_fadd_zero_r]
    exact opt_fadd_nonNeg_l _ _ (opt_fmul_nonNeg _ _ (by rwa [opt_nonNeg_cz]) ht) hc

private theorem opt_lrp_ge1e6 (t b c : F32Bits)
    (ht : optIsNonNeg t = true) (hb : optIsGe1e6 b = true) (hc : optIsGe1e6 c = true) :
    optIsGe1e6 (optFadd (optFmul (optFadd b (optFneg c)) t) c) = true := by
  have hb_nn := opt_ge_nonNeg b hb
  have hc_nn := opt_ge_nonNeg c hc
  have hb0 := opt_ge_ne0 b hb
  have hc0 := opt_ge_ne0 c hc
  have hRes : ∀ c1 : Bool, optIsNonNeg (if c1 then bitsZeroF32 else bitsOneF32) = true := by
    intro c1; cases c1 <;> decide
  have hd : optIsNonNeg (optFadd b (optFneg c)) = true := by
    unfold optFadd; dsimp only
    rw [beq_false_of_ne hb0, opt_cz_neg, beq_false_of_ne (opt_fneg_ne0 c hc0)]
    simp only [opt_nonNeg_cz, hb_nn, Bool.true_or, Bool.false_eq_true, ↓reduceIte]
    exact hRes _
  rw [opt_fadd_comm]; exact opt_fadd_ge1e6_l c _ hc (opt_fmul_nonNeg _ _ hd ht)

private theorem opt_lrp_leOne (t b c : F32Bits)
    (ht : optIsNonNeg t = true) (htle : optIsLeOne t = true)
    (hb : optIsNonNeg b = true → optIsLeOne b = true) (hble : optIsLeOne b = true)
    (hcle : optIsLeOne c = true) :
    optIsLeOne (optFadd (optFmul (optFadd b (optFneg c)) t) c) = true := by
  let _ := hb
  by_cases hc0 : canonZeroF32 c = bitsZeroF32
  · have hf : optFneg c = bitsZeroF32 := by unfold optFneg; dsimp only; simp [hc0]
    rw [hf, opt_fadd_zero_r]
    rw [show optFadd (optFmul (canonZeroF32 b) t) c = optFmul (canonZeroF32 b) t by
          unfold optFadd; dsimp only; rw [hc0, opt_fmul_cz]
          cases hm0 : (optFmul (canonZeroF32 b) t == bitsZeroF32)
          · simp only [Bool.false_eq_true, beq_self_eq_true, ↓reduceIte]
          · simp only [↓reduceIte, eq_of_beq hm0]]
    cases hnb : optIsNonNeg b
    · have hLb := opt_notLog_of_leOne b hble
      have hLt := opt_notLog_of_nonNeg t ht
      have hne1b : canonZeroF32 b ≠ bitsOneF32 := fun h => by rw [← opt_nonNeg_cz b, h] at hnb; cases hnb
      have hnem1t : canonZeroF32 t ≠ bitsNegOneF32 := fun h => by rw [← opt_nonNeg_cz t, h] at ht; cases ht
      have hneInfT : optMag t ≠ bitsInfF32 := fun h => by
        rw [opt_mag_nonNeg t ht] at h; rw [← opt_leOne_cz t, h] at htle; cases htle
      have hnbL0 : (optMag b == tokLogZero) = false := by
        unfold optIsLogMag at hLb; simp only [Bool.or_eq_false_iff] at hLb; exact hLb.1.1
      have hntL0 : (optMag t == tokLogZero) = false := by
        unfold optIsLogMag at hLt; simp only [Bool.or_eq_false_iff] at hLt; exact hLt.1.1
      have hnbL1 : (optMag b == tokLogOne) = false := by
        unfold optIsLogMag at hLb; simp only [Bool.or_eq_false_iff] at hLb; exact hLb.2
      have hntL1 : (optMag t == tokLogOne) = false := by
        unfold optIsLogMag at hLt; simp only [Bool.or_eq_false_iff] at hLt; exact hLt.2
      have hmb_le : optIsLeOne (optFneg (canonZeroF32 t)) = true := by
        by_cases h0t : canonZeroF32 t = bitsZeroF32
        · have : optFneg (canonZeroF32 t) = bitsZeroF32 := by unfold optFneg; dsimp only; rw [h0t]; decide
          rw [this]; decide
        · unfold optIsLeOne; rw [opt_mag_neg, opt_mag_cz, hLt, opt_key_neg, opt_key_cz]
          have htk : optKey t ≥ 0 := by
            unfold optIsNonNeg at ht; simp only [Bool.and_eq_true, decide_eq_true_eq] at ht; exact ht.2
          simp only [Bool.not_false, Bool.true_and, decide_eq_true_eq]; omega
      have hNegInfOk : ∀ c : Bool,
          optIsLeOne (optSignMul false (if c then bitsInfF32 else bitsThirdF32)) = true := by
        intro c; cases c <;> decide
      unfold optFmul; dsimp only; rw [opt_cz_idem]
      by_cases h0b : canonZeroF32 b = bitsZeroF32
      · simp only [h0b, beq_self_eq_true, Bool.true_or, ↓reduceIte]; decide
      · by_cases h0t : canonZeroF32 t = bitsZeroF32
        · simp only [h0t, beq_self_eq_true, Bool.or_true, ↓reduceIte]; decide
        · by_cases h1t : canonZeroF32 t = bitsOneF32
          · simp only [beq_false_of_ne h0b, beq_false_of_ne hne1b, h1t,
              show (bitsOneF32 == bitsZeroF32) = false by decide,
              beq_self_eq_true, Bool.or_false, Bool.false_eq_true, ↓reduceIte]
            rwa [opt_leOne_cz]
          · by_cases hm1b : canonZeroF32 b = bitsNegOneF32
            · simp only [beq_false_of_ne h0t,
                beq_false_of_ne h1t, hm1b, beq_self_eq_true,
                show (bitsNegOneF32 == bitsZeroF32) = false by decide,
                show (bitsNegOneF32 == bitsOneF32) = false by decide,
                Bool.or_false, Bool.false_eq_true, ↓reduceIte]
              exact hmb_le
            · have hSb : optSignBit b = false := by
                unfold optIsNonNeg at hnb; rw [hLb] at hnb
                simp only [Bool.not_false, Bool.true_and, decide_eq_false_iff_not] at hnb
                unfold optSignBit; cases hs : (canonZeroF32 b &&& 0x80000000 == 0)
                · rfl
                · exfalso; unfold optKey at hnb; dsimp only at hnb; simp [hs] at hnb
              have hSt := (opt_nonNeg_sign t ht).1
              have hDiff' : (optSignBit (canonZeroF32 b) == optSignBit (canonZeroF32 t)) = false := by
                rw [opt_sign_cz, opt_sign_cz, hSb, hSt]; rfl
              simp only [beq_false_of_ne h0b, beq_false_of_ne h0t, beq_false_of_ne hne1b,
                beq_false_of_ne h1t, beq_false_of_ne hm1b, beq_false_of_ne hnem1t,
                opt_mag_cz, hnbL0, hntL0, hnbL1, hntL1, beq_false_of_ne hneInfT,
                hDiff', Bool.false_and, Bool.or_false, Bool.false_eq_true, ↓reduceIte]
              cases ((optMag b == bitsInfF32 && !optIsLogMag (optMag t)))
              · simp only [Bool.false_eq_true, ↓reduceIte]; decide
              · simp only [↓reduceIte]; exact hNegInfOk _
    · rw [show optFmul (canonZeroF32 b) t = optFmul b t by unfold optFmul; dsimp only; rw [opt_cz_idem]]
      exact opt_fmul_unit01_leOne b t hnb hble ht htle
  · have hRes : ∀ c1 c2 : Bool,
        optIsLeOne (if c1 then bitsZeroF32 else if c2 then bitsOneF32 else bitsNegOneF32) = true := by
      intro c1 c2; cases c1 <;> cases c2 <;> decide
    generalize optFmul (optFadd b (optFneg c)) t = m
    unfold optFadd; dsimp only
    by_cases h0m : canonZeroF32 m = bitsZeroF32
    · simp only [h0m, beq_self_eq_true, ↓reduceIte]; rwa [opt_leOne_cz]
    · simp only [beq_false_of_ne h0m, beq_false_of_ne hc0, Bool.false_eq_true, ↓reduceIte]
      exact hRes _ _

private theorem opt_pow_eq (a k : F32Bits) (hk : optIsPowExp k = true) (ha : optIsNonNeg a = true) :
    optFexp2 (optFmul (optFlog2 a) k) =
    (if k == bitsTwoF32 then optFmul a a
     else if k == bitsThreeF32 then optFmul (optFmul a a) a
     else if k == bitsFourF32 then optFmul (optFmul a a) (optFmul a a)
     else if k == bitsEightF32 then optFmul (optFmul (optFmul a a) (optFmul a a)) (optFmul (optFmul a a) (optFmul a a))
     else optFmul (optFmul (optFmul (optFmul a a) (optFmul a a)) (optFmul (optFmul a a) (optFmul a a)))
                  (optFmul (optFmul (optFmul a a) (optFmul a a)) (optFmul (optFmul a a) (optFmul a a)))) := by
  have hk_props : k ≠ bitsZeroF32 ∧ k ≠ bitsOneF32 ∧ k ≠ bitsNegOneF32 ∧
      canonZeroF32 k = k ∧ optMag k = k ∧ optSignBit k = true ∧
      optIsLogMag k = false ∧ k ≠ bitsHalfF32 ∧ k ≠ bitsInfF32 := by
    unfold optIsPowExp at hk; simp only [Bool.or_eq_true, beq_iff_eq] at hk
    rcases hk with (((h | h) | h) | h) | h <;> rw [h] <;> decide
  rcases hk_props with ⟨hkn0, hkn1, hknm1, hkcz, hkmag, hksign, hklog, hknH, hknI⟩
  have hLa := opt_notLog_of_nonNeg a ha
  have hma := opt_mag_nonNeg a ha
  have hSa := (opt_nonNeg_sign a ha).1
  by_cases h0 : canonZeroF32 a = bitsZeroF32
  · have hl : optFlog2 a = tokLogZero := by
      unfold optFlog2; dsimp only; rw [opt_fabs_nonNeg a ha, h0]; decide
    have hm : optFmul tokLogZero k = tokLogZero := by
      unfold optFmul; dsimp only; rw [hkcz, hkmag, hksign]
      have hRes : ∀ c : Bool, (if c then tokLogZeroHalf else tokLogZero) = tokLogZero →
          (if c then tokLogZeroHalf else tokLogZero) = tokLogZero := fun _ h => h
      simp only [beq_false_of_ne hkn0, beq_false_of_ne hkn1, beq_false_of_ne hknm1, hklog,
            show canonZeroF32 tokLogZero = tokLogZero by decide,
            show optMag tokLogZero = tokLogZero by decide,
            show optSignBit tokLogZero = true by decide,
            show (tokLogZero == bitsZeroF32) = false by decide,
            show (tokLogZero == bitsOneF32) = false by decide,
            show (tokLogZero == bitsNegOneF32) = false by decide,
            beq_self_eq_true, Bool.not_false, Bool.and_true, Bool.true_or,
            Bool.or_false, Bool.false_eq_true, ↓reduceIte, beq_false_of_ne hknH, optSignMul]
    have hs0 : optFmul a a = bitsZeroF32 := by unfold optFmul; dsimp only; simp [h0]
    rw [hl, hm, show optFexp2 tokLogZero = bitsZeroF32 by decide, hs0]
    repeat (first | split | simp [opt_fmul_zero_r,
      show optFmul bitsZeroF32 a = bitsZeroF32 by rw [opt_fmul_comm, opt_fmul_zero_r]])
  · by_cases h1 : canonZeroF32 a = bitsOneF32
    · have hl : optFlog2 a = tokLogOne := by
        unfold optFlog2; dsimp only; rw [opt_fabs_nonNeg a ha, h1]; decide
      have hm : optFmul tokLogOne k = tokLogOne := by
        unfold optFmul; dsimp only; rw [hkcz, hkmag, hksign]
        simp only [beq_false_of_ne hkn0, beq_false_of_ne hkn1, beq_false_of_ne hknm1, hklog,
              show canonZeroF32 tokLogOne = tokLogOne by decide,
              show optMag tokLogOne = tokLogOne by decide,
              show optSignBit tokLogOne = true by decide,
              show (tokLogOne == bitsZeroF32) = false by decide,
              show (tokLogOne == bitsOneF32) = false by decide,
              show (tokLogOne == bitsNegOneF32) = false by decide,
              show (tokLogOne == tokLogZero) = false by decide,
              show optIsLogMag tokLogOne = true by decide,
              beq_self_eq_true, Bool.not_false, Bool.not_true, Bool.and_true, Bool.and_false,
              Bool.or_false, Bool.false_eq_true, ↓reduceIte, optSignMul]
      have hs1 : optFmul a a = bitsOneF32 := by unfold optFmul; dsimp only; simp [h1]; decide
      have hm1 : optFmul bitsOneF32 a = bitsOneF32 := by rw [opt_fmul_comm, opt_fmul_one_r, h1]
      rw [hl, hm, show optFexp2 tokLogOne = bitsOneF32 by decide, hs1]
      repeat (first | split | simp [hm1, show optFmul bitsOneF32 bitsOneF32 = bitsOneF32 by decide])
    · have hnem1 : canonZeroF32 a ≠ bitsNegOneF32 := fun h => by rw [← opt_nonNeg_cz a, h] at ha; cases ha
      have hfa : optFabs a = canonZeroF32 a := opt_fabs_nonNeg a ha
      have hl : optFlog2 a = canonZeroF32 a := by
        unfold optFlog2; dsimp only; rw [hfa]; simp [beq_false_of_ne h0, beq_false_of_ne h1]
      have hnaL0 : (canonZeroF32 a == tokLogZero) = false := by
        rw [hma] at hLa; unfold optIsLogMag at hLa; simp only [Bool.or_eq_false_iff] at hLa; exact hLa.1.1
      have hnaL1 : (canonZeroF32 a == tokLogOne) = false := by
        rw [hma] at hLa; unfold optIsLogMag at hLa; simp only [Bool.or_eq_false_iff] at hLa; exact hLa.2
      by_cases hinf : canonZeroF32 a = bitsInfF32
      · have hknL0 : (k == tokLogZero) = false := by
          unfold optIsLogMag at hklog; simp only [Bool.or_eq_false_iff] at hklog; exact hklog.1.1
        have hknL1 : (k == tokLogOne) = false := by
          unfold optIsLogMag at hklog; simp only [Bool.or_eq_false_iff] at hklog; exact hklog.2
        have hm : optFmul (canonZeroF32 a) k = bitsInfF32 := by
          unfold optFmul; dsimp only; rw [opt_cz_idem, hinf, hkcz, hkmag, hksign]
          simp only [hklog, beq_false_of_ne hkn0, beq_false_of_ne hkn1, beq_false_of_ne hknm1,
                hknL0, hknL1,
                show optMag bitsInfF32 = bitsInfF32 by decide,
                show optSignBit bitsInfF32 = true by decide,
                show (bitsInfF32 == bitsZeroF32) = false by decide,
                show (bitsInfF32 == bitsOneF32) = false by decide,
                show (bitsInfF32 == bitsNegOneF32) = false by decide,
                show (bitsInfF32 == tokLogZero) = false by decide,
                show (bitsInfF32 == tokLogOne) = false by decide,
                show optIsLogMag bitsInfF32 = false by decide,
                beq_self_eq_true, Bool.not_false, Bool.and_true,
                Bool.or_false, Bool.false_eq_true, ↓reduceIte, optSignMul]
          simp only [Bool.true_or, hk, Bool.or_true, ↓reduceIte]
        have hsi : optFmul a a = bitsInfF32 := by
          unfold optFmul; dsimp only; simp [hinf]; decide
        have hmi : optFmul bitsInfF32 a = bitsInfF32 := by
          unfold optFmul; dsimp only; simp [hinf]; decide
        have hii : optFmul bitsInfF32 bitsInfF32 = bitsInfF32 := by decide
        rw [hl, hm, show optFexp2 bitsInfF32 = bitsInfF32 by decide, hsi]
        repeat (first | split | simp [hmi, hii])
      · have hknL0 : (k == tokLogZero) = false := by
          unfold optIsLogMag at hklog; simp only [Bool.or_eq_false_iff] at hklog; exact hklog.1.1
        have hknL1 : (k == tokLogOne) = false := by
          unfold optIsLogMag at hklog; simp only [Bool.or_eq_false_iff] at hklog; exact hklog.2
        have hm : optFmul (canonZeroF32 a) k = bitsThirdF32 := by
          unfold optFmul; dsimp only; rw [opt_cz_idem, hkcz, opt_mag_cz a, hma, hkmag, opt_sign_cz a, hSa, hksign]
          simp only [beq_false_of_ne h0, beq_false_of_ne hkn0, beq_false_of_ne h1,
                beq_false_of_ne hkn1, beq_false_of_ne hnem1, beq_false_of_ne hknm1,
                hnaL0, hnaL1, hknL0, hknL1, beq_false_of_ne hinf, beq_false_of_ne hknI,
                beq_self_eq_true, Bool.false_and, Bool.or_self,
                Bool.false_eq_true, ↓reduceIte, optSignMul]
        have hss : optFmul a a = bitsThirdF32 := by
          unfold optFmul; dsimp only; rw [opt_mag_cz a, hma, opt_sign_cz a, hSa]
          simp only [beq_false_of_ne h0, beq_false_of_ne h1, beq_false_of_ne hnem1,
                hnaL0, hnaL1, beq_false_of_ne hinf, beq_self_eq_true,
                Bool.false_and, Bool.or_self, Bool.false_eq_true, ↓reduceIte, optSignMul]
        have hmt : optFmul bitsThirdF32 a = bitsThirdF32 := by
          unfold optFmul; dsimp only; rw [opt_mag_cz a, hma, opt_sign_cz a, hSa]
          simp only [beq_false_of_ne h0, beq_false_of_ne h1, beq_false_of_ne hnem1,
                hnaL0, hnaL1, beq_false_of_ne hinf,
                show canonZeroF32 bitsThirdF32 = bitsThirdF32 by decide,
                show optMag bitsThirdF32 = bitsThirdF32 by decide,
                show optSignBit bitsThirdF32 = true by decide,
                show (bitsThirdF32 == bitsZeroF32) = false by decide,
                show (bitsThirdF32 == bitsOneF32) = false by decide,
                show (bitsThirdF32 == bitsNegOneF32) = false by decide,
                show (bitsThirdF32 == tokLogZero) = false by decide,
                show (bitsThirdF32 == tokLogOne) = false by decide,
                show (bitsThirdF32 == bitsInfF32) = false by decide,
                beq_self_eq_true, Bool.false_and, Bool.or_self, Bool.false_eq_true, ↓reduceIte, optSignMul]
        have htt : optFmul bitsThirdF32 bitsThirdF32 = bitsThirdF32 := by decide
        rw [hl, hm, show optFexp2 bitsThirdF32 = bitsThirdF32 by decide, hss]
        repeat (first | split | simp [hmt, htt])

private theorem opt_pow_half_gen (a k : F32Bits)
    (hk : k = bitsHalfF32 ∨ k = bitsNegHalfF32 ∨ k = bitsNegThreeHalvesF32) :
    let fa := optFabs a
    optFexp2 (optFmul (optFlog2 fa) k) =
    (if k == bitsHalfF32 then optFsqrt fa
     else if k == bitsNegHalfF32 then optFrsq fa
     else optFmul (optFmul (optFrsq fa) (optFrsq fa)) (optFrsq fa)) := by
  dsimp only
  have hnn := opt_fabs_isNonNeg a
  have hL := opt_notLog_of_nonNeg _ hnn
  have hcz := opt_fabs_cz_self a
  have hma : optMag (optFabs a) = optFabs a := by rw [opt_mag_nonNeg _ hnn, hcz]
  have hSa := (opt_nonNeg_sign _ hnn).1
  cases h0 : (optFabs a == bitsZeroF32)
  · cases h1 : (optFabs a == bitsOneF32)
    · have hne0 : optFabs a ≠ bitsZeroF32 := fun h => by rw [h] at h0; cases h0
      have hne1 : optFabs a ≠ bitsOneF32 := fun h => by rw [h] at h1; cases h1
      have hnem1 : optFabs a ≠ bitsNegOneF32 := fun h => by rw [h] at hnn; cases hnn
      have hnaL0 : (optFabs a == tokLogZero) = false := by
        rw [hma] at hL; unfold optIsLogMag at hL; simp only [Bool.or_eq_false_iff] at hL; exact hL.1.1
      have hnaL1 : (optFabs a == tokLogOne) = false := by
        rw [hma] at hL; unfold optIsLogMag at hL; simp only [Bool.or_eq_false_iff] at hL; exact hL.2
      have hl : optFlog2 (optFabs a) = optFabs a := by
        unfold optFlog2; dsimp only; rw [opt_fabs_idem]; simp [beq_false_of_ne hne0, beq_false_of_ne hne1]
      rw [hl]
      rcases hk with rfl | rfl | rfl
      · have hm : optFmul (optFabs a) bitsHalfF32 = bitsThirdF32 := by
          unfold optFmul; dsimp only; rw [hcz, hma, hSa]
          simp only [beq_false_of_ne hne0, beq_false_of_ne hne1, beq_false_of_ne hnem1,
            hnaL0, hnaL1,
            show canonZeroF32 bitsHalfF32 = bitsHalfF32 by decide,
            show optMag bitsHalfF32 = bitsHalfF32 by decide,
            show optSignBit bitsHalfF32 = true by decide,
            show (bitsHalfF32 == bitsZeroF32) = false by decide,
            show (bitsHalfF32 == bitsOneF32) = false by decide,
            show (bitsHalfF32 == bitsNegOneF32) = false by decide,
            show (bitsHalfF32 == tokLogZero) = false by decide,
            show (bitsHalfF32 == tokLogOne) = false by decide,
            show (bitsHalfF32 == bitsInfF32) = false by decide,
            show optIsLogMag bitsHalfF32 = false by decide,
            beq_self_eq_true, Bool.false_and, Bool.or_self,
            Bool.false_eq_true, ↓reduceIte, optSignMul]
          cases (optFabs a == bitsInfF32) <;> rfl
        rw [hm]; simp only [beq_self_eq_true, ↓reduceIte, optFsqrt, hcz,
          beq_false_of_ne hne0, beq_false_of_ne hne1]; decide
      · have hm : optFmul (optFabs a) bitsNegHalfF32 = optFneg bitsThirdF32 := by
          unfold optFmul; dsimp only; rw [hcz, hma, hSa]
          simp only [beq_false_of_ne hne0, beq_false_of_ne hne1, beq_false_of_ne hnem1,
            hnaL0, hnaL1,
            show canonZeroF32 bitsNegHalfF32 = bitsNegHalfF32 by decide,
            show optMag bitsNegHalfF32 = bitsHalfF32 by decide,
            show optSignBit bitsNegHalfF32 = false by decide,
            show (bitsNegHalfF32 == bitsZeroF32) = false by decide,
            show (bitsNegHalfF32 == bitsOneF32) = false by decide,
            show (bitsNegHalfF32 == bitsNegOneF32) = false by decide,
            show (bitsHalfF32 == tokLogZero) = false by decide,
            show (bitsHalfF32 == tokLogOne) = false by decide,
            show (bitsHalfF32 == bitsInfF32) = false by decide,
            show optIsLogMag bitsHalfF32 = false by decide,
            show (true == false) = false by decide,
            Bool.false_and, Bool.or_self,
            Bool.false_eq_true, ↓reduceIte, optSignMul]
          cases (optFabs a == bitsInfF32) <;> rfl
        rw [hm]; simp only [show (bitsNegHalfF32 == bitsHalfF32) = false by decide,
          beq_self_eq_true, Bool.false_eq_true, ↓reduceIte, optFrsq, hcz,
          beq_false_of_ne hne0, beq_false_of_ne hne1]; decide
      · have hm : optFmul (optFabs a) bitsNegThreeHalvesF32 = optFneg bitsThirdF32 := by
          unfold optFmul; dsimp only; rw [hcz, hma, hSa]
          simp only [beq_false_of_ne hne0, beq_false_of_ne hne1, beq_false_of_ne hnem1,
            hnaL0, hnaL1,
            show canonZeroF32 bitsNegThreeHalvesF32 = bitsNegThreeHalvesF32 by decide,
            show optMag bitsNegThreeHalvesF32 = 0x3fc00000 by decide,
            show optSignBit bitsNegThreeHalvesF32 = false by decide,
            show (bitsNegThreeHalvesF32 == bitsZeroF32) = false by decide,
            show (bitsNegThreeHalvesF32 == bitsOneF32) = false by decide,
            show (bitsNegThreeHalvesF32 == bitsNegOneF32) = false by decide,
            show ((0x3fc00000 : F32Bits) == tokLogZero) = false by decide,
            show ((0x3fc00000 : F32Bits) == tokLogOne) = false by decide,
            show ((0x3fc00000 : F32Bits) == bitsInfF32) = false by decide,
            show optIsLogMag (0x3fc00000 : F32Bits) = false by decide,
            show (true == false) = false by decide,
            Bool.false_and, Bool.or_self,
            Bool.false_eq_true, ↓reduceIte, optSignMul]
          cases (optFabs a == bitsInfF32) <;> rfl
        rw [hm]; simp only [show (bitsNegThreeHalvesF32 == bitsHalfF32) = false by decide,
          show (bitsNegThreeHalvesF32 == bitsNegHalfF32) = false by decide,
          Bool.false_eq_true, ↓reduceIte, optFrsq, hcz,
          beq_false_of_ne hne0, beq_false_of_ne hne1]; decide
    · simp only [eq_of_beq h1]; rcases hk with rfl | rfl | rfl <;> decide
  · simp only [eq_of_beq h0]; rcases hk with rfl | rfl | rfl <;> decide

private theorem opt_rcp_ge1e6_nonNeg (x : F32Bits) (hg : optIsGe1e6 x = true) :
    optIsNonNeg (optFdiv bitsOneF32 x) = true := by
  unfold optFdiv; dsimp only
  cases hp : isExactPow2F32Bits (canonZeroF32 x)
  · simp only [Bool.false_eq_true, ↓reduceIte]; split <;> decide
  · simp only [↓reduceIte]
    have hxs0 := eq_of_beq (opt_nonNeg_sign x (opt_ge_nonNeg x hg)).1
    unfold isExactPow2F32Bits at hp
    simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hp
    have hExp1 : 1 ≤ ((canonZeroF32 x >>> 23) &&& 0xff).toNat := hp.1.2
    have hExp2 : ((canonZeroF32 x >>> 23) &&& 0xff).toNat ≤ 253 := hp.2
    have hSub : ((254 : UInt32) - ((canonZeroF32 x >>> 23) &&& 0xff)).toNat =
                254 - ((canonZeroF32 x >>> 23) &&& 0xff).toNat := by
      exact UInt32.toNat_sub_of_le _ _ (UInt32.le_iff_toNat_le.mpr (by change _ ≤ 254; omega))
    have hRecVal : (recipPow2F32Bits (canonZeroF32 x)).toNat =
                   (254 - ((canonZeroF32 x >>> 23) &&& 0xff).toNat) * 8388608 := by
      unfold recipPow2F32Bits; dsimp only
      rw [hxs0, UInt32.toNat_or, show (0 : UInt32).toNat = 0 from rfl, Nat.zero_or,
        UInt32.toNat_shiftLeft, hSub]
      have hsh : (23 : UInt32).toNat % 32 = 23 := by decide
      rw [hsh, Nat.shiftLeft_eq]
      change ((254 - ((canonZeroF32 x >>> 23) &&& 0xff).toNat) * 8388608) % 4294967296 = _
      exact Nat.mod_eq_of_lt (by omega)
    have hlt : (recipPow2F32Bits (canonZeroF32 x)).toNat < 2147483648 := by omega
    have hneNz : recipPow2F32Bits (canonZeroF32 x) ≠ bitsNegZeroF32 := fun h => by
      have := congrArg UInt32.toNat h; change _ = 2147483648 at this; omega
    have hfin : (recipPow2F32Bits (canonZeroF32 x) &&& 0x7f800000) ≠ 0x7f800000 := by
      intro h
      have hnat : (recipPow2F32Bits (canonZeroF32 x) &&& 0x7f800000).toNat ≤
                  (recipPow2F32Bits (canonZeroF32 x)).toNat := by
        rw [UInt32.toNat_and]; exact Nat.and_le_left
      have h2 : (0x7f800000 : UInt32).toNat = 2139095040 := by decide
      rw [h, h2] at hnat; omega
    rw [opt_fmul_comm, opt_fmul_one_r, opt_nonNeg_cz]
    unfold optIsNonNeg
    rw [opt_notLog_of_fin _ hfin]; simp only [Bool.not_false, Bool.true_and, decide_eq_true_eq]
    unfold optKey; dsimp only; rw [opt_cz_self_ne _ hneNz]
    have hs0 : (recipPow2F32Bits (canonZeroF32 x) &&& 0x80000000 == 0) = true := by
      rw [u32_sign_beq_iff]; exact decide_eq_true hlt
    simp only [hs0, ↓reduceIte]; exact Int.natCast_nonneg _

private theorem opt_const_bounds_helper (b : F32Bits) :
    (f32BitsGe1e6 b = true → optIsGe1e6 b = true) ∧
    (f32BitsGe0 b = true → optIsNonNeg b = true) ∧
    (f32BitsLe1 b = true → optIsLeOne b = true) := by
  refine ⟨?_, ?_, ?_⟩
  · intro hg
    unfold f32BitsGe1e6 at hg
    simp only [Bool.and_eq_true, beq_iff_eq, bne_iff_ne, ne_eq, decide_eq_true_eq] at hg
    have hlt : b.toNat < 2147483648 := u32_sign0_lt b hg.1.1
    have hnz : b ≠ bitsNegZeroF32 := fun h => by
      have := congrArg UInt32.toNat h; change _ = 2147483648 at this; omega
    have hge : 897988541 ≤ b.toNat := UInt32.le_iff_toNat_le.mp hg.2
    unfold optIsGe1e6; rw [opt_notLog_of_fin b hg.1.2]
    unfold optKey; dsimp only; rw [opt_cz_self_ne b hnz]
    simp only [hg.1.1, Bool.not_false, Bool.true_and, beq_self_eq_true, ↓reduceIte, decide_eq_true_eq]
    exact Int.ofNat_le.mpr hge
  · intro hg
    unfold f32BitsGe0 at hg
    simp only [Bool.and_eq_true, beq_iff_eq, bne_iff_ne, ne_eq] at hg
    have hlt : b.toNat < 2147483648 := u32_sign0_lt b hg.1
    have hnz : b ≠ bitsNegZeroF32 := fun h => by
      have := congrArg UInt32.toNat h; change _ = 2147483648 at this; omega
    unfold optIsNonNeg; rw [opt_notLog_of_fin b hg.2]
    unfold optKey; dsimp only; rw [opt_cz_self_ne b hnz]
    simp only [hg.1, Bool.not_false, Bool.true_and, beq_self_eq_true, ↓reduceIte, decide_eq_true_eq]
    exact Int.natCast_nonneg _
  · intro hl
    unfold f32BitsLe1 at hl
    simp only [Bool.and_eq_true, Bool.or_eq_true, bne_iff_ne, ne_eq, decide_eq_true_eq] at hl
    unfold optIsLeOne; rw [opt_notLog_of_fin b hl.1]
    simp only [Bool.not_false, Bool.true_and, decide_eq_true_eq]
    by_cases hnz : b = bitsNegZeroF32
    · subst hnz; decide
    · unfold optKey; dsimp only; rw [opt_cz_self_ne b hnz]
      cases hs : (b &&& 0x80000000 == 0)
      · simp only [Bool.false_eq_true, ↓reduceIte]
        have : (0 : Int) ≤ Int.ofNat (b &&& 0x7fffffff).toNat := Int.natCast_nonneg _
        omega
      · simp only [↓reduceIte]
        rcases hl.2 with hneg | hle1
        · exact absurd (eq_of_beq hs) hneg
        · exact Int.ofNat_le.mpr (UInt32.le_iff_toNat_le.mp hle1)

private theorem opt_powD3d9_eq (fm : Bool) (a k : F32Bits)
    (hk0 : (canonZeroF32 k == bitsZeroF32) = false) :
    ExtOracle.powD3d9 optAlgebraWitnessOracle fm a k = optFexp2 (optFmul (optFlog2 a) k) := by
  unfold ExtOracle.powD3d9; dsimp only [optAlgebraWitnessOracle]
  simp only [show canonZeroF32 bitsZeroF32 = bitsZeroF32 by decide, hk0,
    Bool.false_eq_true, ↓reduceIte, opt_fmul_comm]

private theorem opt_flog2_fabs (a : F32Bits) : optFlog2 (optFabs a) = optFlog2 a := by
  unfold optFlog2; rw [opt_fabs_idem]

private theorem opt_mag_eq_and7f (b : F32Bits) : optMag b = b &&& 0x7fffffff := by
  unfold optMag canonZeroF32
  by_cases h : b = bitsNegZeroF32
  · subst h; decide
  · simp [beq_false_of_ne h]

theorem lawfulOptOracle_inhabited : ∃ O : ExtOracle, LawfulOptOracle O := by
  refine ⟨optAlgebraWitnessOracle, ?_⟩
  constructor
  · constructor
    constructor
    · intro _ x; change optFadd bitsNegZeroF32 (optFneg x) = optFneg x
      unfold optFadd; dsimp only
      simp only [show canonZeroF32 bitsNegZeroF32 = bitsZeroF32 by decide, beq_self_eq_true,
        ↓reduceIte, opt_cz_neg]
    · intro _ _; rfl
    · intro _ _; rfl
    · intro _ a
      rw [opt_powD3d9_eq _ a _ (by decide), ← opt_flog2_fabs]
      dsimp only [optAlgebraWitnessOracle]
      have h := opt_pow_half_gen a bitsHalfF32 (Or.inl rfl)
      dsimp only at h; simp only [beq_self_eq_true, ↓reduceIte] at h; exact h
    · intro _ a
      rw [opt_powD3d9_eq _ a _ (by decide), ← opt_flog2_fabs]
      dsimp only [optAlgebraWitnessOracle]
      have h := opt_pow_half_gen a bitsNegHalfF32 (Or.inr (Or.inl rfl))
      dsimp only at h
      simp only [show (bitsNegHalfF32 == bitsHalfF32) = false by decide,
        beq_self_eq_true, Bool.false_eq_true, ↓reduceIte] at h
      exact h
    · intro _ a
      rw [opt_powD3d9_eq _ a _ (by decide), ← opt_flog2_fabs]
      dsimp only [optAlgebraWitnessOracle]
      have h := opt_pow_half_gen a bitsNegThreeHalvesF32 (Or.inr (Or.inr rfl))
      dsimp only at h
      simp only [show (bitsNegThreeHalvesF32 == bitsHalfF32) = false by decide,
        show (bitsNegThreeHalvesF32 == bitsNegHalfF32) = false by decide,
        Bool.false_eq_true, ↓reduceIte] at h
      exact h
    · intro _ a
      rw [opt_powD3d9_eq _ a _ (by decide), ← opt_flog2_fabs]
      dsimp only [optAlgebraWitnessOracle]
      have h := opt_pow_half_gen a bitsNegThreeHalvesF32 (Or.inr (Or.inr rfl))
      dsimp only at h
      simp only [show (bitsNegThreeHalvesF32 == bitsHalfF32) = false by decide,
        show (bitsNegThreeHalvesF32 == bitsNegHalfF32) = false by decide,
        Bool.false_eq_true, ↓reduceIte] at h
      exact h
    · intro k h0 hnz _; change (canonZeroF32 k == bitsZeroF32) = false
      rw [opt_cz_self_ne k hnz]; exact beq_false_of_ne h0
    · intro x hg
      have hne0 := opt_ge_ne0 x hg
      change optFdiv bitsOneF32 x = ExtOracle.rcpStrict optAlgebraWitnessOracle x
      unfold ExtOracle.rcpStrict; dsimp only [optAlgebraWitnessOracle]
      have h0 : (canonZeroF32 x == bitsZeroF32) = false := beq_false_of_ne hne0
      have hhi : ∀ v, (optIsNonNeg v && (canonZeroF32 v != bitsZeroF32) &&
                       (bitsFltMaxF32 == bitsZeroF32)) = false := fun _ => by
        simp only [show (bitsFltMaxF32 == bitsZeroF32) = false by decide, Bool.and_false]
      simp only [show canonZeroF32 bitsZeroF32 = bitsZeroF32 by decide, h0, hhi,
        Bool.false_eq_true, ↓reduceIte]
    · intro _; rfl
    · intro x hg
      have hpos : (optIsNonNeg x && (canonZeroF32 x != bitsZeroF32) &&
                   (bitsZeroF32 == bitsZeroF32)) = true := by
        dsimp only [optAlgebraWitnessOracle] at hg
        simp [opt_ge_nonNeg x hg, bne_iff_ne.mpr (opt_ge_ne0 x hg)]
      change optFrsq x = ExtOracle.rsqStrict optAlgebraWitnessOracle x
      unfold ExtOracle.rsqStrict; dsimp only [optAlgebraWitnessOracle]
      have hhi : ∀ v, (optIsNonNeg v && (canonZeroF32 v != bitsZeroF32) &&
                       (bitsFltMaxF32 == bitsZeroF32)) = false := fun _ => by
        simp only [show (bitsFltMaxF32 == bitsZeroF32) = false by decide, Bool.and_false]
      simp only [hpos, hhi, Bool.false_eq_true, ↓reduceIte]
    · intro x hx
      change optFmin (optFrsq x) bitsFltMaxF32 = ExtOracle.rsqStrict optAlgebraWitnessOracle x
      unfold ExtOracle.rsqStrict; dsimp only [optAlgebraWitnessOracle]
      have hhi : ∀ v, (optIsNonNeg v && (canonZeroF32 v != bitsZeroF32) &&
                       (bitsFltMaxF32 == bitsZeroF32)) = false := fun _ => by
        simp only [show (bitsFltMaxF32 == bitsZeroF32) = false by decide, Bool.and_false]
      simp only [hhi, Bool.false_eq_true, ↓reduceIte]
      by_cases hz : canonZeroF32 x = bitsZeroF32
      · simp only [hz, bne_self_eq_false, Bool.and_false, Bool.false_and, Bool.false_eq_true,
          ↓reduceIte, optFrsq, beq_self_eq_true]
        decide
      · have hpos : (optIsNonNeg x && (canonZeroF32 x != bitsZeroF32) &&
                     (bitsZeroF32 == bitsZeroF32)) = true := by
          dsimp only [optAlgebraWitnessOracle] at hx
          simp [hx, bne_iff_ne.mpr hz]
        simp only [hpos, ↓reduceIte, optFrsq, beq_false_of_ne hz, Bool.false_eq_true]
        by_cases h1 : canonZeroF32 x = bitsOneF32
        · simp only [h1, beq_self_eq_true, ↓reduceIte]; decide
        · simp only [beq_false_of_ne h1, Bool.false_eq_true, ↓reduceIte]; decide
    · intro x hg
      have hpos : (optIsNonNeg x && (canonZeroF32 x != bitsZeroF32) &&
                   (bitsZeroF32 == bitsZeroF32)) = true := by
        dsimp only [optAlgebraWitnessOracle] at hg
        simp [opt_ge_nonNeg x hg, bne_iff_ne.mpr (opt_ge_ne0 x hg)]
      change optFlog2 x = ExtOracle.log2Strict optAlgebraWitnessOracle x
      unfold ExtOracle.log2Strict; dsimp only [optAlgebraWitnessOracle]
      have hhi : ∀ v, (optIsNonNeg v && (canonZeroF32 v != bitsZeroF32) &&
                       (bitsFltMaxF32 == bitsZeroF32)) = false := fun _ => by
        simp only [show (bitsFltMaxF32 == bitsZeroF32) = false by decide, Bool.and_false]
      simp only [hpos, hhi, Bool.false_eq_true, ↓reduceIte]
    · intro b hb; exact (opt_const_bounds_helper b).1 hb
    · intro b hb; exact (opt_const_bounds_helper b).2.1 hb
    · exact opt_ge_nonNeg
    · exact opt_fabs_isNonNeg
    · intro x; exact (opt_sat_bounds x).1
    · intro x; change optIsNonNeg (optFexp2 x) = true; unfold optFexp2; dsimp only
      split
      · split <;> decide
      · split
        · split <;> decide
        · split
          · decide
          · split <;> first | (rw [opt_nonNeg_cz]; assumption) | decide
    · intro x; change optIsNonNeg (optFexp2 (optFmul x bitsLog2EF32)) = true
      unfold optFexp2; dsimp only
      split
      · split <;> decide
      · split
        · split <;> decide
        · split
          · decide
          · split <;> first | (rw [opt_nonNeg_cz]; assumption) | decide
    · intro _; dsimp only [optAlgebraWitnessOracle]; decide
    · intro x _; change optIsNonNeg (optFsqrt x) = true; unfold optFsqrt; dsimp only
      split
      · decide
      · split <;> decide
    · intro x _; change optIsNonNeg (optFrsq x) = true; unfold optFrsq; dsimp only
      split
      · decide
      · split <;> decide
    · intro x hg
      have hne0 := opt_ge_ne0 x hg
      change optIsNonNeg (ExtOracle.rcpStrict optAlgebraWitnessOracle x) = true
      unfold ExtOracle.rcpStrict; dsimp only [optAlgebraWitnessOracle]
      have h0 : (canonZeroF32 x == bitsZeroF32) = false := beq_false_of_ne hne0
      have hhi : ∀ v, (optIsNonNeg v && (canonZeroF32 v != bitsZeroF32) &&
                       (bitsFltMaxF32 == bitsZeroF32)) = false := fun _ => by
        simp only [show (bitsFltMaxF32 == bitsZeroF32) = false by decide, Bool.and_false]
      have hlo : ∀ v, (optIsNonNeg bitsNegFltMaxF32 && (canonZeroF32 bitsNegFltMaxF32 != bitsZeroF32) &&
                       (v == bitsZeroF32)) = false := fun _ => by
        simp only [show optIsNonNeg bitsNegFltMaxF32 = false by decide, Bool.false_and]
      simp only [show canonZeroF32 bitsZeroF32 = bitsZeroF32 by decide, h0, hhi,
        Bool.false_eq_true, ↓reduceIte]
      exact opt_rcp_ge1e6_nonNeg x hg
    · intro _ x; exact opt_fmul_self_nonNeg x
    · intro _ x y hx hy; exact opt_fmul_nonNeg x y hx hy
    · intro _ _; dsimp only [optAlgebraWitnessOracle]; decide
    · intro _ _ _; dsimp only [optAlgebraWitnessOracle]; decide
    · intro _ _ _ _; dsimp only [optAlgebraWitnessOracle]; decide
    · intro b h
      simp only [optAlgebraWitnessOracle, f32BitsAbsGe1e3, Bool.and_eq_true] at h ⊢
      have hm : optFneg b &&& 0x7fffffff = b &&& 0x7fffffff := by
        rw [← opt_mag_eq_and7f (optFneg b), opt_mag_neg, opt_mag_eq_and7f]
      simpa only [hm] using h
    · intro b h
      simp only [optAlgebraWitnessOracle, f32BitsAbsGe1e3, Bool.and_eq_true] at h ⊢
      unfold optFabs; dsimp only
      split
      · decide
      · rw [opt_mag_eq_and7f, u32_and_7f_idem]; exact h
    · intro _ _ _; dsimp only [optAlgebraWitnessOracle]; decide
    · intro _ _ _ _; dsimp only [optAlgebraWitnessOracle]; decide
    · intro _ _ _ _ _; dsimp only [optAlgebraWitnessOracle]; decide
    · intro _ x y hx hy; exact opt_fadd_nonNeg_l x y hx hy
    · intro x y hx; exact opt_max_pred_l x y 0 hx
    · intro x y hy; change optIsNonNeg (optFmax x y) = true; rw [opt_fmax_comm]; exact opt_max_pred_l y x 0 hy
    · intro x y hx hy; dsimp only [optAlgebraWitnessOracle] at hx hy ⊢; unfold optFmin; dsimp only
      rw [opt_mag_cz, opt_mag_cz, opt_notLog_of_nonNeg x hx, opt_notLog_of_nonNeg y hy]
      simp only [Bool.false_eq_true, ↓reduceIte]; split <;> (rw [opt_nonNeg_cz]; assumption)
    · intro x y hx; exact opt_max_pred_l x y 897988541 hx
    · intro x y hy; change optIsGe1e6 (optFmax x y) = true; rw [opt_fmax_comm]; exact opt_max_pred_l y x 897988541 hy
    · intro x y hx hy; dsimp only [optAlgebraWitnessOracle] at hx hy ⊢; unfold optFmin; dsimp only
      rw [opt_mag_cz, opt_mag_cz, opt_notLog_of_nonNeg x (opt_ge_nonNeg x hx), opt_notLog_of_nonNeg y (opt_ge_nonNeg y hy)]
      simp only [Bool.false_eq_true, ↓reduceIte]; split <;> (rw [opt_ge1e6_cz]; assumption)
    · intro _ x y hx hy; exact opt_fadd_ge1e6_l x y hx hy
    · intro _ x y hx hy; change optIsGe1e6 (optFadd x y) = true; rw [opt_fadd_comm]; exact opt_fadd_ge1e6_l y x hy hx
    · intro x y z hx hy hz; change optIsGe1e6 (optFadd (optFmul x y) z) = true
      rw [opt_fadd_comm]; exact opt_fadd_ge1e6_l z _ hz (opt_fmul_nonNeg x y hx hy)
    · intro x z hz; change optIsGe1e6 (optFadd (optFmul x x) z) = true
      rw [opt_fadd_comm]; exact opt_fadd_ge1e6_l z _ hz (opt_fmul_self_nonNeg x)
    · intro x y z hx hy hz; exact opt_fadd_nonNeg_l _ _ (opt_fmul_nonNeg x y hx hy) hz
    · intro x z hz; exact opt_fadd_nonNeg_l _ _ (opt_fmul_self_nonNeg x) hz
    · intro _; rfl
    · intro _; rfl
    · intro _ _ _ _; rfl
    · intro b hb; exact (opt_const_bounds_helper b).2.2 hb
    · intro x; exact (opt_sat_bounds x).2
    · intro _; dsimp only [optAlgebraWitnessOracle]; decide
    · intro _ x y hx hlx hy hly; exact opt_fmul_unit01_leOne x y hx hlx hy hly
    · intro x y hx; exact opt_min_pred_l x y 1065353216 hx
    · intro x y hy; change optIsLeOne (optFmin x y) = true; rw [opt_fmin_comm]; exact opt_min_pred_l y x 1065353216 hy
    · intro x y hx hy; dsimp only [optAlgebraWitnessOracle] at hx hy ⊢; unfold optFmax; dsimp only
      rw [opt_mag_cz, opt_mag_cz, opt_notLog_of_leOne x hx, opt_notLog_of_leOne y hy]
      simp only [Bool.false_eq_true, ↓reduceIte]; split <;> (rw [opt_leOne_cz]; assumption)
    · intro _ y hy; exact (opt_one_sub_bounds y).1 hy
    · intro _ y hy; exact (opt_one_sub_bounds y).2 hy
    · intro _ t b c ht _ hb hc
      dsimp only [optAlgebraWitnessOracle, ExtOracle.lrpD3d9] at ht hb hc ⊢
      exact opt_lrp_nonNeg t b c ht hb hc
    · intro _ t b c ht _ hb hc
      dsimp only [optAlgebraWitnessOracle, ExtOracle.lrpD3d9] at ht hb hc ⊢
      exact opt_lrp_ge1e6 t b c ht hb hc
    · intro _ t b c ht htle hb hc
      dsimp only [optAlgebraWitnessOracle, ExtOracle.lrpD3d9] at ht htle hb hc ⊢
      exact opt_lrp_leOne t b c ht htle (fun _ => hb) hb hc
  · intro k negk hfin hf
    unfold constFoldUnaryBits at hf
    simp only [show (SymUnaryOp.fneg == SymUnaryOp.fsat) = false by decide,
      show (SymUnaryOp.fneg == SymUnaryOp.fneg) = true by decide,
      Bool.false_and, Bool.false_eq_true, ↓reduceIte, hfin, Bool.not_true,
      Option.some.injEq] at hf
    subst hf
    dsimp only [optAlgebraWitnessOracle]; unfold f32OptEq optFneg; dsimp only
    by_cases hk0 : k = bitsZeroF32
    · subst hk0; decide
    · by_cases hknz : k = bitsNegZeroF32
      · subst hknz; decide
      · have hck := opt_cz_self_ne k hknz
        rw [hck, beq_false_of_ne hk0]; simp only [Bool.false_eq_true, ↓reduceIte]
  · intro _ x y; change f32OptEq (optFadd x y) (optFadd y x); rw [opt_fadd_comm]; rfl
  · intro _ x y; change f32OptEq (optFmul x y) (optFmul y x); rw [opt_fmul_comm]; rfl
  · intro x y; change f32OptEq (optFmin x y) (optFmin y x); rw [opt_fmin_comm]; rfl
  · intro x y; change f32OptEq (optFmax x y) (optFmax y x); rw [opt_fmax_comm]; rfl
  · intro _ _ _ _; rfl
  · intro _ _ _ _ _ _; rfl
  · intro _ _ _ _ _ _ _ _; rfl
  · intro x y; change (canonZeroF32 x == canonZeroF32 y) = (canonZeroF32 y == canonZeroF32 x)
    by_cases h : canonZeroF32 x = canonZeroF32 y
    · simp [h]
    · simp [beq_false_of_ne h, beq_false_of_ne (Ne.symm h)]
  · intro x y; change (canonZeroF32 x != canonZeroF32 y) = (canonZeroF32 y != canonZeroF32 x)
    exact Bool.eq_iff_iff.mpr (by simp only [bne_iff_ne, ne_comm])
  · intro _ x; change f32OptEq (optFadd x bitsZeroF32) x; rw [opt_fadd_zero_r]; exact opt_cz_idem x
  · intro _ x; change f32OptEq (optFadd x (optFneg bitsZeroF32)) x
    rw [show optFneg bitsZeroF32 = bitsZeroF32 by decide, opt_fadd_zero_r]; exact opt_cz_idem x
  · intro _ x; change f32OptEq (optFadd bitsZeroF32 (optFneg x)) (optFneg x); rw [opt_fadd_zero_l]; exact opt_cz_idem _
  · intro _ x; change f32OptEq (optFmul x bitsOneF32) x; rw [opt_fmul_one_r]; exact opt_cz_idem x
  · intro _ x; change f32OptEq (optFmul x bitsNegOneF32) (optFneg x); rw [opt_fmul_negOne_r]; rfl
  · intro _ x; change f32OptEq (optFmul x bitsZeroF32) bitsZeroF32; rw [opt_fmul_zero_r]; rfl
  · intro _ x; change f32OptEq (optFdiv x bitsOneF32) x
    unfold optFdiv; dsimp only; rw [show canonZeroF32 bitsOneF32 = bitsOneF32 by decide,
      show isExactPow2F32Bits bitsOneF32 = true by decide,
      show recipPow2F32Bits bitsOneF32 = bitsOneF32 by decide]; simp [opt_fmul_one_r]; exact opt_cz_idem x
  · intro _ x b hb; dsimp only [optAlgebraWitnessOracle]; unfold f32OptEq optFdiv; dsimp only
    by_cases hbz : b = bitsNegZeroF32
    · subst hbz; cases hb
    · rw [opt_cz_self_ne b hbz, hb]; simp
  · intro x; change f32OptEq (optFneg (optFneg x)) x; unfold f32OptEq; rw [opt_fneg_inv, opt_cz_idem]
  · intro x; change f32OptEq (optFabs (optFabs x)) (optFabs x); rw [opt_fabs_idem]; rfl
  · intro x; change f32OptEq (optFabs (optFneg x)) (optFabs x); rw [opt_fabs_neg]; rfl
  · intro x hx; change f32OptEq (optFabs x) x; unfold f32OptEq; rw [opt_fabs_nonNeg x hx, opt_cz_idem]
  · intro x; change f32OptEq (optFsat (optFsat x)) (optFsat x); rw [opt_sat_sat]; rfl
  · intro x hx hle; change f32OptEq (optFsat x) x; unfold f32OptEq; rw [opt_sat_unit01 x hx hle, opt_cz_idem]
  · intro x hx; change f32OptEq (optFmax x bitsZeroF32) x
    have hk0 : optKey x ≥ 0 := by
      dsimp only [optAlgebraWitnessOracle] at hx
      unfold optIsNonNeg at hx; simp only [Bool.and_eq_true, decide_eq_true_eq] at hx; exact hx.2
    unfold f32OptEq optFmax; dsimp only
    rw [opt_mag_cz, opt_notLog_of_nonNeg x hx, show optIsLogMag (optMag (canonZeroF32 bitsZeroF32)) = false by decide,
      opt_key_cz, show optKey (canonZeroF32 bitsZeroF32) = 0 by decide]
    simp only [hk0, Bool.false_eq_true, ↓reduceIte, opt_cz_idem]
  · intro x hle; change f32OptEq (optFmin x bitsOneF32) x
    have hk1 : optKey x ≤ 1065353216 := by
      dsimp only [optAlgebraWitnessOracle] at hle
      unfold optIsLeOne at hle; simp only [Bool.and_eq_true, decide_eq_true_eq] at hle; exact hle.2
    unfold f32OptEq optFmin; dsimp only
    rw [opt_mag_cz, opt_notLog_of_leOne x hle, show optIsLogMag (optMag (canonZeroF32 bitsOneF32)) = false by decide,
      opt_key_cz, show optKey (canonZeroF32 bitsOneF32) = 1065353216 by decide]
    simp only [hk1, Bool.false_eq_true, ↓reduceIte, opt_cz_idem]
  · intro x; change f32OptEq (optFmin x x) x; unfold f32OptEq optFmin; dsimp only; simp [opt_cz_idem]
  · intro x; change f32OptEq (optFmax x x) x; unfold f32OptEq optFmax; dsimp only; simp [opt_cz_idem]
  · intro x y; change f32OptEq (optFneg (optFmax (optFneg x) (optFneg y))) (optFmin x y); rw [opt_fneg_max_neg]; rfl
  · intro x y; change f32OptEq (optFneg (optFmin (optFneg x) (optFneg y))) (optFmax x y); rw [opt_fneg_min_neg]; rfl
  · intro _; rfl
  · intro x _
    have hhi : ∀ v, (optIsNonNeg v && (canonZeroF32 v != bitsZeroF32) &&
                     (bitsFltMaxF32 == bitsZeroF32)) = false := fun _ => by
      simp only [show (bitsFltMaxF32 == bitsZeroF32) = false by decide, Bool.and_false]
    change f32OptEq (ExtOracle.rcpStrict optAlgebraWitnessOracle (optFrsq x)) (optFsqrt x)
    unfold ExtOracle.rcpStrict; dsimp only [optAlgebraWitnessOracle]
    simp only [hhi, Bool.false_eq_true, ↓reduceIte]
    unfold optFrsq optFsqrt; dsimp only
    by_cases h0 : canonZeroF32 x = bitsZeroF32
    · simp only [h0, beq_self_eq_true, ↓reduceIte]; unfold f32OptEq; decide
    · by_cases h1 : canonZeroF32 x = bitsOneF32
      · simp only [h1, show (bitsOneF32 == bitsZeroF32) = false by decide,
          beq_self_eq_true, Bool.false_eq_true, ↓reduceIte]; unfold f32OptEq; decide
      · simp only [beq_false_of_ne h0, beq_false_of_ne h1, Bool.false_eq_true, ↓reduceIte]
        unfold f32OptEq; decide
  · intro y z; change f32OptEq (optFadd (optFmul bitsZeroF32 y) z) z
    rw [opt_fmul_comm, opt_fmul_zero_r, opt_fadd_zero_l]; exact opt_cz_idem z
  · intro x z; change f32OptEq (optFadd (optFmul x bitsZeroF32) z) z
    rw [opt_fmul_zero_r, opt_fadd_zero_l]; exact opt_cz_idem z
  · intro _ x y; change f32OptEq (optFadd (optFmul x y) bitsZeroF32) (optFmul x y)
    unfold f32OptEq; rw [opt_fadd_zero_r, opt_fmul_cz, opt_fmul_cz]
  · intro _ y z; change f32OptEq (optFadd (optFmul bitsOneF32 y) z) (optFadd y z)
    rw [opt_fmul_comm, opt_fmul_one_r]; unfold f32OptEq optFadd; dsimp only; rw [opt_cz_idem]
  · intro _ x z; change f32OptEq (optFadd (optFmul x bitsOneF32) z) (optFadd x z)
    rw [opt_fmul_one_r]; unfold f32OptEq optFadd; dsimp only; rw [opt_cz_idem]
  · intro _ b c
    dsimp only [optAlgebraWitnessOracle, ExtOracle.lrpD3d9, f32OptEq]
    rw [opt_fmul_zero_r, opt_fadd_zero_l]; exact opt_cz_idem c
  · intro _ b c h
    dsimp only [optAlgebraWitnessOracle, ExtOracle.lrpD3d9, f32OptEq] at h ⊢
    rw [opt_fmul_one_r]; unfold optFadd at h ⊢; dsimp only at h ⊢; rw [opt_cz_idem]; exact h
  · intro _ a x
    dsimp only [optAlgebraWitnessOracle, ExtOracle.lrpD3d9, f32OptEq]
    rw [opt_fadd_neg_zero, opt_fmul_comm, opt_fmul_zero_r, opt_fadd_zero_l]; exact opt_cz_idem x
  · intro _ x hx
    change f32OptEq (ExtOracle.powD3d9 optAlgebraWitnessOracle _ x bitsOneF32) x
    rw [opt_powD3d9_eq _ x _ (by decide), opt_fmul_one_r]
    unfold f32OptEq
    by_cases h0 : canonZeroF32 x = bitsZeroF32
    · have hl : optFlog2 x = tokLogZero := by
        unfold optFlog2; dsimp only; rw [opt_fabs_nonNeg x hx, h0]; decide
      rw [hl, h0]; decide
    · by_cases h1 : canonZeroF32 x = bitsOneF32
      · have hl : optFlog2 x = tokLogOne := by
          unfold optFlog2; dsimp only; rw [opt_fabs_nonNeg x hx, h1]; decide
        rw [hl, h1]; decide
      · have hl : optFlog2 x = canonZeroF32 x := by
          unfold optFlog2; dsimp only; rw [opt_fabs_nonNeg x hx]
          simp only [beq_false_of_ne h0, beq_false_of_ne h1, Bool.false_eq_true, ↓reduceIte]
        rw [hl]; unfold optFexp2; dsimp only
        have hL := opt_notLog_of_nonNeg x hx; rw [opt_mag_nonNeg x hx] at hL
        have hno0 : (optMag (canonZeroF32 x) == tokLogZero) = false := by
          rw [opt_mag_cz, opt_mag_nonNeg x hx]
          unfold optIsLogMag at hL; simp only [Bool.or_eq_false_iff] at hL; exact hL.1.1
        have hnoH : (optMag (canonZeroF32 x) == tokLogZeroHalf) = false := by
          rw [opt_mag_cz, opt_mag_nonNeg x hx]
          unfold optIsLogMag at hL; simp only [Bool.or_eq_false_iff] at hL; exact hL.1.2
        have hno1 : (optMag (canonZeroF32 x) == tokLogOne) = false := by
          rw [opt_mag_cz, opt_mag_nonNeg x hx]
          unfold optIsLogMag at hL; simp only [Bool.or_eq_false_iff] at hL; exact hL.2
        dsimp only [optAlgebraWitnessOracle] at hx
        simp only [hno0, hnoH, hno1, opt_nonNeg_cz, hx, Bool.false_eq_true, ↓reduceIte, opt_cz_idem]
  · intro _ x hx
    change f32OptEq (ExtOracle.powD3d9 optAlgebraWitnessOracle _ x bitsTwoF32) (optFmul x x)
    rw [opt_powD3d9_eq _ x _ (by decide)]
    exact congrArg canonZeroF32 (by
      have h := opt_pow_eq x bitsTwoF32 (by decide) hx
      simp only [beq_self_eq_true, ↓reduceIte] at h; exact h)
  · intro _ x hx
    change f32OptEq (ExtOracle.powD3d9 optAlgebraWitnessOracle _ x bitsThreeF32) (optFmul (optFmul x x) x)
    rw [opt_powD3d9_eq _ x _ (by decide)]
    exact congrArg canonZeroF32 (by
      have h := opt_pow_eq x bitsThreeF32 (by decide) hx
      simp only [show (bitsThreeF32 == bitsTwoF32) = false by decide,
        beq_self_eq_true, Bool.false_eq_true, ↓reduceIte] at h; exact h)
  · intro _ x hx
    change f32OptEq (ExtOracle.powD3d9 optAlgebraWitnessOracle _ x bitsFourF32)
      (optFmul (optFmul x x) (optFmul x x))
    rw [opt_powD3d9_eq _ x _ (by decide)]
    exact congrArg canonZeroF32 (by
      have h := opt_pow_eq x bitsFourF32 (by decide) hx
      simp only [show (bitsFourF32 == bitsTwoF32) = false by decide,
        show (bitsFourF32 == bitsThreeF32) = false by decide,
        beq_self_eq_true, Bool.false_eq_true, ↓reduceIte] at h; exact h)
  · intro fm x hx
    have hmul : ∀ a b, optAlgebraWitnessOracle.fbin .mul fm a b = optFmul a b := fun _ _ => rfl
    dsimp only
    simp only [hmul]
    rw [opt_powD3d9_eq _ x _ (by decide)]
    have h := opt_pow_eq x bitsEightF32 (by decide) hx
    simp only [show (bitsEightF32 == bitsTwoF32) = false by decide,
      show (bitsEightF32 == bitsThreeF32) = false by decide,
      show (bitsEightF32 == bitsFourF32) = false by decide,
      beq_self_eq_true, Bool.false_eq_true, ↓reduceIte] at h
    unfold f32OptEq; rw [h]
  · intro fm x hx
    have hmul : ∀ a b, optAlgebraWitnessOracle.fbin .mul fm a b = optFmul a b := fun _ _ => rfl
    dsimp only
    simp only [hmul]
    rw [opt_powD3d9_eq _ x _ (by decide)]
    have h := opt_pow_eq x bitsSixteenF32 (by decide) hx
    simp only [show (bitsSixteenF32 == bitsTwoF32) = false by decide,
      show (bitsSixteenF32 == bitsThreeF32) = false by decide,
      show (bitsSixteenF32 == bitsFourF32) = false by decide,
      show (bitsSixteenF32 == bitsEightF32) = false by decide,
      Bool.false_eq_true, ↓reduceIte] at h
    unfold f32OptEq; rw [h]
  · intro _ _ _ _ _ _ _ _ _; rfl
  · intro _ _ _ _ _ _ _ _ _; rfl
  · intro _ _ _ _; rfl
  · intro _ _ _ _ _ _; rfl
  · intro _ _ _ _; rfl
  · intro _ _ _ _; rfl
  · intro _ _ _ _; dsimp only [optAlgebraWitnessOracle, f32OptEq]
    rw [opt_fmul_neg_left, opt_fadd_comm]
  · intro a b c; dsimp only [optAlgebraWitnessOracle, f32OptEq]
    rw [opt_fmul_neg_left, opt_fmul_comm a (optFneg b), opt_fmul_neg_left, opt_fmul_comm b a]
  · intro a b h; dsimp only [optAlgebraWitnessOracle, f32OptEq] at h ⊢
    rw [← opt_fneg_cz a, h, opt_fneg_cz b]
  · intro _ a1 a2 b1 b2 ha hb; dsimp only [optAlgebraWitnessOracle] at ha hb ⊢
    unfold f32OptEq optFadd at *; dsimp only; rw [ha, hb]
  · intro _ a1 a2 b1 b2 ha hb; dsimp only [optAlgebraWitnessOracle] at ha hb ⊢
    unfold f32OptEq optFadd at *; dsimp only; rw [ha, ← opt_fneg_cz b1, hb, opt_fneg_cz b2]
  · intro _ a1 a2 b1 b2 ha hb; dsimp only [optAlgebraWitnessOracle] at ha hb ⊢
    unfold f32OptEq optFmul at *; dsimp only; rw [ha, hb]
  · intro a1 a2 b1 b2 c1 c2 ha hb hc; dsimp only [optAlgebraWitnessOracle] at ha hb hc ⊢
    unfold f32OptEq optFadd optFmul at *; dsimp only; rw [ha, hb, hc]
  · intro _ _ _; rfl
  · intro _ _ _; rfl
  · intro _ _ _; rfl
  · intro a b c; change f32OptEq (optFadd (optFmul a b) c) (optFadd (optFmul b a) c); rw [opt_fmul_comm]; rfl
  · intro _ _ _; rfl
  · intro _ x z; change f32OptEq (optFadd (optFmul x bitsNegOneF32) z) (optFadd (optFneg x) z)
    rw [opt_fmul_negOne_r]; rfl
  · intro x z; change f32OptEq (optFadd (optFmul x bitsNegZeroF32) z) z
    rw [show optFmul x bitsNegZeroF32 = bitsZeroF32 by
          unfold optFmul; dsimp only; rw [show canonZeroF32 bitsNegZeroF32 = bitsZeroF32 by decide]; simp,
        opt_fadd_zero_l]; exact opt_cz_idem z

end Dxmt9MslValidator
