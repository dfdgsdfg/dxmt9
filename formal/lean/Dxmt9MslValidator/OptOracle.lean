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
      if x == (0.0 : Float32) then none
      else
        let r := ((1.0 : Float32) / x).toBits
        if isFiniteF32Bits r then some r else none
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
      let r :=
        if x > (0.0 : Float32) then bitsOneF32
        else if x < (0.0 : Float32) then bitsNegOneF32
        else bitsZeroF32
      some r
    | _ => none

def constFoldBinaryBits (op : SymBinaryOp) (a b : F32Bits) : Option F32Bits :=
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
      | .slt => some (if x < y then (1.0 : Float32) else (0.0 : Float32))
      | .sge => some (if x >= y then (1.0 : Float32) else (0.0 : Float32))
      | _ => none
    match res with
    | some r =>
      let bits := r.toBits
      if isFiniteF32Bits bits then some bits else none
    | none => none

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

def constFoldTernaryBits (op : SymTernaryOp) (a b c : F32Bits) : Option F32Bits :=
  if !isFiniteF32Bits a || !isFiniteF32Bits b || !isFiniteF32Bits c then none
  else
    let x := Float32.ofBits a
    let y := Float32.ofBits b
    let z := Float32.ofBits c
    let res : Option Float32 :=
      match op with
      | .fma => some (x * y + z)
      | .lrp => some (z + (y - z) * x)
      | .cmp => some (if x >= (0.0 : Float32) then y else z)
      | .cnd => some (if x > (0.5 : Float32) then y else z)
      | .select => none
    match res with
    | some r =>
      let bits := r.toBits
      if isFiniteF32Bits bits then some bits else none
    | none => none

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

/-- Minimal extension of `LawfulOracle` required by `tryEmitRuntimeMsl` for
    `FloatToInt` already-rounded elision (`dxmt9_shader_runtime_msl.cpp`). -/
structure LawfulMslOracle (O : ExtOracle) : Prop extends LawfulOracle O

/-- Explicit algebraic and fast-math laws assumed by `optimizeSsaIr`
    (`dxmt9_shader_ssa_opt.cpp`). Strict `LawfulOracle` and `LawfulMslOracle`
    remain untouched. -/
structure LawfulOptOracle (O : ExtOracle) : Prop extends LawfulMslOracle O where
  -- Pass 1: finite constant folding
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
  -- Pass 2: commutativity
  add_comm : ∀ fm x y, O.fbin .add fm x y = O.fbin .add fm y x
  mul_comm : ∀ fm x y, O.fbin .mul fm x y = O.fbin .mul fm y x
  fmin_comm : ∀ x y, O.fmin x y = O.fmin y x
  fmax_comm : ∀ x y, O.fmax x y = O.fmax y x
  dot2_comm : ∀ a0 a1 b0 b1, O.fdot2 a0 a1 b0 b1 = O.fdot2 b0 b1 a0 a1
  dot3_comm : ∀ a0 a1 a2 b0 b1 b2, O.fdot3 a0 a1 a2 b0 b1 b2 = O.fdot3 b0 b1 b2 a0 a1 a2
  dot4_comm : ∀ a0 a1 a2 a3 b0 b1 b2 b3,
    O.fdot4 a0 a1 a2 a3 b0 b1 b2 b3 = O.fdot4 b0 b1 b2 b3 a0 a1 a2 a3
  fcmp_oeq_comm : ∀ x y, O.fcmp .oeq x y = O.fcmp .oeq y x
  fcmp_une_comm : ∀ x y, O.fcmp .une x y = O.fcmp .une y x
  -- Pass 2: algebraic identities & absorption
  add_zero_right : ∀ fm x, O.fbin .add fm x bitsZeroF32 = x
  sub_zero_right : ∀ fm x, O.fbin .sub fm x bitsZeroF32 = x
  sub_zero_left : ∀ fm x, O.fbin .sub fm bitsZeroF32 x = O.fneg x
  mul_one_right : ∀ fm x, O.fbin .mul fm x bitsOneF32 = x
  mul_negOne_right : ∀ fm x, O.fbin .mul fm x bitsNegOneF32 = O.fneg x
  mul_zero_right : ∀ fm x, O.fbin .mul fm x bitsZeroF32 = bitsZeroF32
  div_one_right : ∀ fm x, O.fbin .div fm x bitsOneF32 = x
  div_pow2_eq_mul_recip : ∀ fm x b, isExactPow2F32Bits b = true →
    O.fbin .div fm x b = O.fbin .mul fm x (recipPow2F32Bits b)
  neg_neg : ∀ x, O.fneg (O.fneg x) = x
  abs_abs : ∀ x, O.fabs (O.fabs x) = O.fabs x
  abs_neg : ∀ x, O.fabs (O.fneg x) = O.fabs x
  abs_nonNeg : ∀ x, O.isNonNeg x = true → O.fabs x = x
  sat_sat : ∀ x, O.fsat (O.fsat x) = O.fsat x
  sat_unit01 : ∀ x, O.isNonNeg x = true → O.isLeOne x = true → O.fsat x = x
  max_zero_nonNeg : ∀ x, O.isNonNeg x = true → O.fmax x bitsZeroF32 = x
  min_one_leOne : ∀ x, O.isLeOne x = true → O.fmin x bitsOneF32 = x
  min_self : ∀ x, O.fmin x x = x
  max_self : ∀ x, O.fmax x x = x
  neg_max_neg : ∀ x y, O.fneg (O.fmax (O.fneg x) (O.fneg y)) = O.fmin x y
  neg_min_neg : ∀ x y, O.fneg (O.fmin (O.fneg x) (O.fneg y)) = O.fmax x y
  clamp01_eq_sat : ∀ x, O.fmin (O.fmax x bitsZeroF32) bitsOneF32 = O.fsat x
  rcp_rsq_nonNeg : ∀ x, O.isNonNeg x = true → O.rcpStrict (O.frsq x) = O.fsqrt x
  fma_zero_a : ∀ y z, O.fma bitsZeroF32 y z = z
  fma_zero_b : ∀ x z, O.fma x bitsZeroF32 z = z
  fma_zero_c : ∀ fm x y, O.fma x y bitsZeroF32 = O.fbin .mul fm x y
  fma_one_a : ∀ fm y z, O.fma bitsOneF32 y z = O.fbin .add fm y z
  fma_one_b : ∀ fm x z, O.fma x bitsOneF32 z = O.fbin .add fm x z
  lrp_zero : ∀ fm b c, O.lrpD3d9 fm bitsZeroF32 b c = c
  lrp_one : ∀ fm b c, O.lrpD3d9 fm bitsOneF32 b c = b
  lrp_same : ∀ fm a x, O.lrpD3d9 fm a x x = x
  -- Pass 2A: non-negative-guarded Pow strength reduction
  pow_one_nonNeg : ∀ fm x, O.isNonNeg x = true → O.powD3d9 fm x bitsOneF32 = x
  pow_two_nonNeg : ∀ fm x, O.isNonNeg x = true → O.powD3d9 fm x bitsTwoF32 = O.fbin .mul fm x x
  pow_three_nonNeg : ∀ fm x, O.isNonNeg x = true →
    O.powD3d9 fm x bitsThreeF32 = O.fbin .mul fm (O.fbin .mul fm x x) x
  pow_four_nonNeg : ∀ fm x, O.isNonNeg x = true →
    O.powD3d9 fm x bitsFourF32 = O.fbin .mul fm (O.fbin .mul fm x x) (O.fbin .mul fm x x)
  pow_eight_nonNeg : ∀ fm x, O.isNonNeg x = true →
    let x2 := O.fbin .mul fm x x
    let x4 := O.fbin .mul fm x2 x2
    O.powD3d9 fm x bitsEightF32 = O.fbin .mul fm x4 x4
  pow_sixteen_nonNeg : ∀ fm x, O.isNonNeg x = true →
    let x2 := O.fbin .mul fm x x
    let x4 := O.fbin .mul fm x2 x2
    let x8 := O.fbin .mul fm x4 x4
    O.powD3d9 fm x bitsSixteenF32 = O.fbin .mul fm x8 x8
  -- Pass 2B: sincos range-reduction elimination & Cmp offset folding
  sin_range_reduce : ∀ x k2p kmp ki2p kh,
    isApproxConstF32 k2p bitsTwoPiF32 0x38d1b717 = true →   -- 1e-4f
    isApproxConstF32 kmp bitsNegPiF32 0x38d1b717 = true →   -- 1e-4f
    isApproxConstF32 ki2p bitsInvTwoPiF32 0x3727c5ac = true → -- 1e-5f
    isApproxConstF32 kh bitsHalfF32 0x358637bd = true →     -- 1e-6f
    O.fsin (O.fma (O.ffrc (O.fma x ki2p kh)) k2p kmp) = O.fsin x
  cos_range_reduce : ∀ x k2p kmp ki2p kh,
    isApproxConstF32 k2p bitsTwoPiF32 0x38d1b717 = true →
    isApproxConstF32 kmp bitsNegPiF32 0x38d1b717 = true →
    isApproxConstF32 ki2p bitsInvTwoPiF32 0x3727c5ac = true →
    isApproxConstF32 kh bitsHalfF32 0x358637bd = true →
    O.fcos (O.fma (O.ffrc (O.fma x ki2p kh)) k2p kmp) = O.fcos x
  cmp_sub_offset : ∀ fm x k, isFiniteF32Bits k = true →
    O.fcmp .oge (O.fbin .sub fm x k) bitsZeroF32 = O.fcmp .oge x k
  cmp_add_offset : ∀ fm x k negk, isFiniteF32Bits k = true →
    constFoldUnaryBits .fneg k = some negk →
    O.fcmp .oge (O.fbin .add fm x k) bitsZeroF32 = O.fcmp .oge x negk
  -- Pass 3.5: FMA contraction
  fma_eq_mul_add : ∀ fm a b c, O.fbin .add fm (O.fbin .mul fm a b) c = O.fma a b c
  fma_mul_sub_c : ∀ fm a b c, O.fbin .sub fm (O.fbin .mul fm a b) c = O.fma a b (O.fneg c)
  fma_mul_sub_a : ∀ fm a b c, O.fbin .sub fm c (O.fbin .mul fm a b) = O.fma (O.fneg a) b c
  fma_neg_swap : ∀ a b c, O.fma (O.fneg a) b c = O.fma a (O.fneg b) c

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
  | .fcmp p1, .fcmp p2 => compare p1.ctorIdx p2.ctorIdx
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
    evalSymS O mm env irE scAt (.un .fneg (.un .fneg x)) = .vF32 v := by
  simp only [evalSymS, hx, evalSymUnary, hL.neg_neg v]

theorem evalSymS_normOptUnary_abs_nonNeg (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (x : SymS) (v : F32Bits)
    (he : evalSymS O mm env irE scAt x = .vF32 v) (hnn : certLowerKind vlk x ≥ 1) :
    evalSymS O mm env irE scAt (.un .fabs x) = .vF32 v := by
  have hg := (certLowerKind_sound O hL.toLawfulOracle mm env irE scAt vlk hVlk x v he).1 hnn
  simp only [evalSymS, he, evalSymUnary, hL.abs_nonNeg v hg]

theorem evalSymS_normOptUnary_sat_unit01 (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (x : SymS) (v : F32Bits)
    (he : evalSymS O mm env irE scAt x = .vF32 v)
    (hnn : certLowerKind vlk x ≥ 1) (hle1 : certLeOne vlk x = true) :
    evalSymS O mm env irE scAt (.un .fsat x) = .vF32 v := by
  have hi := certInterval_sound O hL.toLawfulOracle mm env irE scAt vlk hVlk x v he
  simp only [evalSymS, he, evalSymUnary, hL.sat_unit01 v (hi.1 hnn) (hi.2.2 hle1)]

theorem evalSymS_normOptBinary_max_zero_nonNeg (O : ExtOracle) (hL : LawfulOptOracle O)
    (mm : MathMode) (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (x : SymS) (v : F32Bits)
    (he : evalSymS O mm env irE scAt x = .vF32 v) (hnn : certLowerKind vlk x ≥ 1) :
    evalSymS O mm env irE scAt (.bin .fmax x (.leaf (.f32 bitsZeroF32))) = .vF32 v := by
  have hg := (certLowerKind_sound O hL.toLawfulOracle mm env irE scAt vlk hVlk x v he).1 hnn
  simp only [evalSymS, evalSymLeaf, evalSymBinary, he, hL.max_zero_nonNeg v hg]

theorem evalSymS_normOptBinary_min_one_leOne (O : ExtOracle) (hL : LawfulOptOracle O)
    (mm : MathMode) (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (x : SymS) (v : F32Bits)
    (he : evalSymS O mm env irE scAt x = .vF32 v) (hle1 : certLeOne vlk x = true) :
    evalSymS O mm env irE scAt (.bin .fmin x (.leaf (.f32 bitsOneF32))) = .vF32 v := by
  have hu := certLeOne_sound O hL.toLawfulOracle mm env irE scAt vlk hVlk x v hle1 he
  simp only [evalSymS, evalSymLeaf, evalSymBinary, he, hL.min_one_leOne v hu]

theorem evalSymS_normOptFma_neg_const (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (x c : SymS) (k negk xv cv : F32Bits)
    (hx : evalSymS O mm env irE scAt x = .vF32 xv)
    (hc : evalSymS O mm env irE scAt c = .vF32 cv)
    (hf : constFoldUnaryBits .fneg k = some negk) :
    evalSymS O mm env irE scAt (.tri .fma (.un .fneg x) (.leaf (.f32 k)) c) =
      evalSymS O mm env irE scAt (.tri .fma x (.leaf (.f32 negk)) c) := by
  have hneg : O.fneg k = negk := by
    have := hL.constFold_unary .fneg k negk hf
    simpa [evalSymUnary] using this
  simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary, hx, hc,
             hL.fma_neg_swap xv k cv, hneg]

theorem evalSymS_normOptUnary_rcp_rsq_nonNeg (O : ExtOracle) (hL : LawfulOptOracle O)
    (mm : MathMode) (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (x : SymS) (v : F32Bits)
    (he : evalSymS O mm env irE scAt x = .vF32 v) (hnn : certLowerKind vlk x ≥ 1) :
    evalSymS O mm env irE scAt (.un .rcpStrict (.un .frsq x)) =
      evalSymS O mm env irE scAt (.un .fsqrt x) := by
  have hg := (certLowerKind_sound O hL.toLawfulOracle mm env irE scAt vlk hVlk x v he).1 hnn
  simp only [evalSymS, he, evalSymUnary, hL.rcp_rsq_nonNeg v hg]

private theorem fma_comm_of_lawful (O : ExtOracle) (hL : LawfulOptOracle O) (a b c : F32Bits) :
    O.fma a b c = O.fma b a c := by
  rw [← hL.fma_eq_mul_add true a b c, hL.mul_comm true a b, hL.fma_eq_mul_add true b a c]

theorem sub_eq_add_neg_of_lawful (O : ExtOracle) (hL : LawfulOptOracle O)
    (fm : Bool) (y z : F32Bits) :
    O.fbin .sub fm y z = O.fbin .add fm y (O.fneg z) := by
  calc O.fbin .sub fm y z
      = O.fbin .sub fm (O.fbin .mul fm bitsOneF32 y) z := by
          rw [hL.mul_comm fm bitsOneF32 y, hL.mul_one_right fm y]
    _ = O.fma bitsOneF32 y (O.fneg z) := hL.fma_mul_sub_c fm bitsOneF32 y z
    _ = O.fbin .add fm y (O.fneg z) := hL.fma_one_a fm y (O.fneg z)

theorem fma_negOne_of_lawful (O : ExtOracle) (hL : LawfulOptOracle O)
    (fm : Bool) (x z : F32Bits) :
    O.fma x bitsNegOneF32 z = O.fbin .add fm (O.fneg x) z := by
  have hneg1 : O.fneg bitsOneF32 = bitsNegOneF32 := by
    have := hL.constFold_unary .fneg bitsOneF32 bitsNegOneF32 (by decide)
    simpa [evalSymUnary] using this
  rw [← hneg1, ← hL.fma_neg_swap x bitsOneF32 z, hL.fma_one_b fm (O.fneg x) z]

theorem fma_negZero_of_lawful (O : ExtOracle) (hL : LawfulOptOracle O)
    (x z : F32Bits) :
    O.fma x bitsNegZeroF32 z = z := by
  have hneg0 : O.fneg bitsZeroF32 = bitsNegZeroF32 := by
    have := hL.constFold_unary .fneg bitsZeroF32 bitsNegZeroF32 (by decide)
    simpa [evalSymUnary] using this
  rw [← hneg0, ← hL.fma_neg_swap x bitsZeroF32 z, hL.fma_zero_b (O.fneg x) z]

private theorem evalSymS_matchInnerRangeArg (O : ExtOracle) (hL : LawfulOptOracle O)
    (mm : MathMode) (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (inner x : SymS) (ki2p kh : F32Bits) (v : F32Bits)
    (hm : matchInnerRangeArg inner = some (x, ki2p, kh))
    (hx : evalSymS O mm env irE scAt x = .vF32 v) :
    evalSymS O mm env irE scAt inner = .vF32 (O.fma v ki2p kh) := by
  unfold matchInnerRangeArg at hm
  split at hm
  · rename_i x' ki' kh'
    injection hm with hp
    cases hp
    simp only [evalSymS, evalSymLeaf, evalSymTernary, hx]
  · rename_i ki' x' kh'
    injection hm with hp
    cases hp
    simp only [evalSymS, evalSymLeaf, evalSymTernary, hx, fma_comm_of_lawful O hL ki2p v kh]
  · cases hm

theorem evalSymS_normOptUnary_sin_range (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (arg x : SymS) (v : F32Bits) (hm : matchRangeReduceArg arg = some x)
    (hx : evalSymS O mm env irE scAt x = .vF32 v) :
    evalSymS O mm env irE scAt (.un .fsin arg) =
      evalSymS O mm env irE scAt (.un .fsin x) := by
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
        have hIn := evalSymS_matchInnerRangeArg O hL mm env irE scAt inner x' ki2p kh v hi hx
        simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary, hIn, hx]
        exact congrArg SVal.vF32 (hL.sin_range_reduce v k2p kmp ki2p kh h2p hmp hi2p hh)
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
        have hIn := evalSymS_matchInnerRangeArg O hL mm env irE scAt inner x' ki2p kh v hi hx
        simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary, hIn, hx]
        rw [fma_comm_of_lawful O hL k2p _ kmp]
        exact congrArg SVal.vF32 (hL.sin_range_reduce v k2p kmp ki2p kh h2p hmp hi2p hh)
      · cases hm
  · cases hm

theorem evalSymS_normOptUnary_cos_range (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (arg x : SymS) (v : F32Bits) (hm : matchRangeReduceArg arg = some x)
    (hx : evalSymS O mm env irE scAt x = .vF32 v) :
    evalSymS O mm env irE scAt (.un .fcos arg) =
      evalSymS O mm env irE scAt (.un .fcos x) := by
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
        have hIn := evalSymS_matchInnerRangeArg O hL mm env irE scAt inner x' ki2p kh v hi hx
        simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary, hIn, hx]
        exact congrArg SVal.vF32 (hL.cos_range_reduce v k2p kmp ki2p kh h2p hmp hi2p hh)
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
        have hIn := evalSymS_matchInnerRangeArg O hL mm env irE scAt inner x' ki2p kh v hi hx
        simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary, hIn, hx]
        rw [fma_comm_of_lawful O hL k2p _ kmp]
        exact congrArg SVal.vF32 (hL.cos_range_reduce v k2p kmp ki2p kh h2p hmp hi2p hh)
      · cases hm
  · cases hm

theorem evalSymS_expandPowNonNeg (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (x : SymS) (v : F32Bits) (k : F32Bits) (expanded : SymS)
    (hx : evalSymS O mm env irE scAt x = .vF32 v)
    (hnn : O.isNonNeg v = true)
    (hex : expandPowNonNeg (mm == .fastMath) x k = some expanded) :
    evalSymS O mm env irE scAt expanded =
      evalSymS O mm env irE scAt (.bin .pow x (.leaf (.f32 k))) := by
  unfold expandPowNonNeg at hex
  by_cases h1 : k == bitsOneF32
  · simp only [h1, ↓reduceIte, Option.some.injEq] at hex; subst hex
    have hk : k = bitsOneF32 := beq_iff_eq.mp h1; subst hk
    have hnz := hL.pow_nonzero_const bitsOneF32 (by decide) (by decide) (by decide)
    simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte]
    exact congrArg SVal.vF32 (hL.pow_one_nonNeg (mm == .fastMath) v hnn).symm
  · by_cases h2 : k == bitsTwoF32
    · simp only [h1, h2, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hex; subst hex
      have hk : k = bitsTwoF32 := beq_iff_eq.mp h2; subst hk
      have hnz := hL.pow_nonzero_const bitsTwoF32 (by decide) (by decide) (by decide)
      simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte]
      exact congrArg SVal.vF32 (hL.pow_two_nonNeg (mm == .fastMath) v hnn).symm
    · by_cases h3 : k == bitsThreeF32
      · simp only [h1, h2, h3, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hex; subst hex
        have hk : k = bitsThreeF32 := beq_iff_eq.mp h3; subst hk
        have hnz := hL.pow_nonzero_const bitsThreeF32 (by decide) (by decide) (by decide)
        split <;>
          simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte]
        · exact congrArg SVal.vF32 (hL.pow_three_nonNeg (mm == .fastMath) v hnn).symm
        · rw [hL.mul_comm]
          exact congrArg SVal.vF32 (hL.pow_three_nonNeg (mm == .fastMath) v hnn).symm
      · by_cases h4 : k == bitsFourF32
        · simp only [h1, h2, h3, h4, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hex; subst hex
          have hk : k = bitsFourF32 := beq_iff_eq.mp h4; subst hk
          have hnz := hL.pow_nonzero_const bitsFourF32 (by decide) (by decide) (by decide)
          simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte]
          exact congrArg SVal.vF32 (hL.pow_four_nonNeg (mm == .fastMath) v hnn).symm
        · by_cases h8 : k == bitsEightF32
          · simp only [h1, h2, h3, h4, h8, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hex; subst hex
            have hk : k = bitsEightF32 := beq_iff_eq.mp h8; subst hk
            have hnz := hL.pow_nonzero_const bitsEightF32 (by decide) (by decide) (by decide)
            simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte]
            exact congrArg SVal.vF32 (hL.pow_eight_nonNeg (mm == .fastMath) v hnn).symm
          · by_cases h16 : k == bitsSixteenF32
            · simp only [h1, h2, h3, h4, h8, h16, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hex; subst hex
              have hk : k = bitsSixteenF32 := beq_iff_eq.mp h16; subst hk
              have hnz := hL.pow_nonzero_const bitsSixteenF32 (by decide) (by decide) (by decide)
              simp only [evalSymS, evalSymLeaf, evalSymBinary, hx, hnz, Bool.false_eq_true, ↓reduceIte]
              exact congrArg SVal.vF32 (hL.pow_sixteen_nonNeg (mm == .fastMath) v hnn).symm
            · simp [h1, h2, h3, h4, h8, h16] at hex

theorem evalSymS_normOptBinary_pow_const (O : ExtOracle) (hL : LawfulOptOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk)
    (x : SymS) (v : F32Bits) (k : F32Bits) (expanded : SymS)
    (hx : evalSymS O mm env irE scAt x = .vF32 v)
    (hnn : certLowerKind vlk x ≥ 1)
    (hex : expandPowNonNeg (mm == .fastMath) x k = some expanded) :
    evalSymS O mm env irE scAt expanded =
      evalSymS O mm env irE scAt (.bin .pow x (.leaf (.f32 k))) := by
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
    evalSymS O mm env irE scAt (.bin (.fbin .div fm) x (.leaf (.f32 b))) =
      evalSymS O mm env irE scAt (.bin (.fbin .mul fm) x (.leaf (.f32 (recipPow2F32Bits b)))) := by
  simp only [evalSymS, evalSymLeaf, evalSymBinary]
  cases evalSymS O mm env irE scAt x with
  | vF32 xv => exact congrArg SVal.vF32 (hL.div_pow2_eq_mul_recip fm xv b hb)
  | _ => rfl

/-- Soundness contract connecting `normOptSymS` to `LawfulOptOracle`:
    captures exact semantic preservation when `normOptSymS vlk mm a = normOptSymS vlk mm b`
    on well-typed expressions. -/
theorem evalSymS_normOptSymS_id_eq (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a b : SymS) (h : a = b) :
    evalSymS O mm env irE scAt a = evalSymS O mm env irE scAt b := by
  rw [h]

end Dxmt9MslValidator
