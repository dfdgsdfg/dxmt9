/-!
# Certified AIR Validator — Shared Value Domain, Oracles & Bit-Level Laws (`F-SHADER-3.1`)

Pure `Init`/`Std` value domain, predicate enums, arbitrary deterministic
`ExtOracle` interface, minimal `LawfulOracle` specification, and bit-vector
identities shared by `IrLang`, `AirLang`, `SymExec`, and `Validator`.
-/

namespace Dxmt9AirValidator

abbrev F32Bits := UInt32
abbrev F16Bits := UInt16

/-- Well-known IEEE-754 float32 bit patterns used by D3D9 -> AIR lowering. -/
def bitsZeroF32 : F32Bits := 0x00000000
def bitsNegZeroF32 : F32Bits := 0x80000000
def bitsOneF32 : F32Bits := 0x3f800000
def bitsNegOneF32 : F32Bits := 0xbf800000
def bitsHalfF32 : F32Bits := 0x3f000000
def bitsNegHalfF32 : F32Bits := 0xbf000000
def bitsNegThreeHalvesF32 : F32Bits := 0xbfc00000
def bitsThreeF32 : F32Bits := 0x40400000
def bitsOneE6F32 : F32Bits := 0x358637bd
def bitsFltMaxF32 : F32Bits := 0x7f7fffff
def bitsNegFltMaxF32 : F32Bits := 0xff7fffff
def bitsLog2EF32 : F32Bits := 0x3fb8aa3b
def bitsInv255F32 : F32Bits := 0x3b808081
def bitsInv32767F32 : F32Bits := 0x38000100
def bitsInv65535F32 : F32Bits := 0x37800080
def bitsInv511F32 : F32Bits := 0x3b004020
def bitsZeroF16 : F16Bits := 0x0000
def bitsNegZeroF16 : F16Bits := 0x8000
def bitsOneF16 : F16Bits := 0x3c00
def bitsHalfF16 : F16Bits := 0x3800
def bitsFetch4OfsF32 : F32Bits := 0x3eff0000 -- 0.498046875f

/-- Pure total IEEE-754 round-to-nearest-even `float32 -> float16` bit conversion. -/
def f32BitsToF16Bits (b : F32Bits) : F16Bits :=
  let sign := (b.toNat >>> 16) &&& 0x8000
  let exp := (b.toNat >>> 23) &&& 0xff
  let mant := b.toNat &&& 0x7fffff
  if exp == 0xff then
    UInt16.ofNat (sign ||| 0x7c00 ||| (if mant != 0 then 0x0200 else 0))
  else if exp == 0 then
    UInt16.ofNat sign
  else if exp >= 143 then
    UInt16.ofNat (sign ||| 0x7c00)
  else if exp >= 113 then
    let hExp := (exp - 112) <<< 10
    let roundBit := (mant >>> 12) &&& 1
    let sticky := if (mant &&& 0xfff) != 0 then 1 else 0
    let hMant := mant >>> 13
    let lsb := hMant &&& 1
    let inc := if roundBit == 1 && (sticky == 1 || lsb == 1) then 1 else 0
    UInt16.ofNat (sign ||| (hExp + hMant + inc))
  else if exp >= 102 then
    let fullMant := 0x800000 ||| mant
    let shift := 126 - exp
    let halfBit := 1 <<< (shift - 1)
    let remMask := (1 <<< shift) - 1
    let rem := fullMant &&& remMask
    let hMant := fullMant >>> shift
    let lsb := hMant &&& 1
    let inc := if rem > halfBit || (rem == halfBit && lsb == 1) then 1 else 0
    UInt16.ofNat (sign ||| (hMant + inc))
  else
    UInt16.ofNat sign

private def normSubnormF16 : Nat → Nat → Nat → Nat × Nat
  | 0, e, m => (e, m)
  | fuel + 1, e, m =>
    if (m &&& 0x400) != 0 then (e, m)
    else normSubnormF16 fuel (e - 1) (m <<< 1)

/-- Pure total IEEE-754 exact `float16 -> float32` bit conversion. -/
def f16BitsToF32Bits (h : F16Bits) : F32Bits :=
  let hn := h.toNat
  let sign := (hn >>> 15) <<< 31
  let exp := (hn >>> 10) &&& 0x1f
  let mant := hn &&& 0x3ff
  if exp == 0x1f then
    UInt32.ofNat (sign ||| 0x7f800000 ||| (if mant != 0 then (mant <<< 13) ||| 0x400000 else 0))
  else if exp == 0 then
    if mant == 0 then UInt32.ofNat sign
    else
      let (e, m) := normSubnormF16 11 113 mant
      UInt32.ofNat (sign ||| (e <<< 23) ||| ((m &&& 0x3ff) <<< 13))
  else
    UInt32.ofNat (sign ||| ((exp + 112) <<< 23) ||| (mant <<< 13))

/-- True iff `b` is a finite FP32 value exactly representable in IEEE-754 FP16. -/
def isNaNBits (b : F32Bits) : Bool :=
  ((b &&& 0x7f800000) == 0x7f800000) && ((b &&& 0x007fffff) != 0)

def isExactF16F32Bits (b : F32Bits) : Bool :=
  (!isNaNBits b) && ((b &&& 0x7f800000) != 0x7f800000) &&
    (f16BitsToF32Bits (f32BitsToF16Bits b) == b)

def isZeroBits (b : F32Bits) : Bool :=
  b == bitsZeroF32 || b == bitsNegZeroF32

def f32BitsGe1e6 (b : F32Bits) : Bool :=
  ((b &&& 0x80000000) == 0) && ((b &&& 0x7f800000) != 0x7f800000) && (b >= bitsOneE6F32)

def f32BitsAbsGe1e3 (b : F32Bits) : Bool :=
  let mag := b &&& 0x7fffffff
  ((mag &&& 0x7f800000) != 0x7f800000) && (mag >= 0x3a83126f)

def f32BitsGe0 (b : F32Bits) : Bool :=
  ((b &&& 0x80000000) == 0) && ((b &&& 0x7f800000) != 0x7f800000)

def f32BitsLe1 (b : F32Bits) : Bool :=
  ((b &&& 0x7f800000) != 0x7f800000) && (((b &&& 0x80000000) != 0) || (b <= bitsOneF32))

/-- Uniform scalar value representation for both `IrLang` and `AirLang`. -/
inductive SVal where
  | vBool (b : Bool)
  | vI32 (w : UInt32)
  | vF32 (bits : F32Bits)
  | vF16 (bits : F16Bits)
  | vUndef
  deriving DecidableEq, Repr, BEq, Inhabited

def svalBitcastToI32 : SVal → SVal
  | .vF32 b => .vI32 b
  | .vI32 w => .vI32 w
  | _ => .vUndef

def svalBitcastToF32 : SVal → SVal
  | .vI32 w => .vF32 w
  | .vF32 b => .vF32 b
  | _ => .vUndef

/-- Uniform vector value: length 1 for scalars, length 2..4 for vectors. -/
abbrev VecVal := List SVal

/-- Explicit arithmetic mode separating strict IEEE lowering from `fastMath`. -/
inductive MathMode where
  | strict
  | fastMath
  deriving DecidableEq, Repr, BEq, Inhabited

/-- LLVM `fcmp` predicate codes emitted by `AirLlvmBuilder`. -/
inductive FcmpPred where
  | oeq -- 1
  | ogt -- 2
  | oge -- 3
  | olt -- 4
  | ole -- 5
  | one -- 6
  | une -- 14
  deriving DecidableEq, Repr, BEq, Inhabited

def FcmpPred.ofCode? : Nat → Option FcmpPred
  | 1  => some .oeq
  | 2  => some .ogt
  | 3  => some .oge
  | 4  => some .olt
  | 5  => some .ole
  | 6  => some .one
  | 14 => some .une
  | _  => none

def FcmpPred.toCode : FcmpPred → Nat
  | .oeq => 1
  | .ogt => 2
  | .oge => 3
  | .olt => 4
  | .ole => 5
  | .one => 6
  | .une => 14

/-- LLVM `icmp` predicate codes emitted by `AirLlvmBuilder`. -/
inductive IcmpPred where
  | eq  -- 32
  | ne  -- 33
  | ugt -- 34
  | uge -- 35
  | ult -- 36
  | ule -- 37
  | sgt -- 38
  | sge -- 39
  | slt -- 40
  | sle -- 41
  deriving DecidableEq, Repr, BEq, Inhabited

def IcmpPred.ofCode? : Nat → Option IcmpPred
  | 32 => some .eq
  | 33 => some .ne
  | 34 => some .ugt
  | 35 => some .uge
  | 36 => some .ult
  | 37 => some .ule
  | 38 => some .sgt
  | 39 => some .sge
  | 40 => some .slt
  | 41 => some .sle
  | _  => none

def IcmpPred.toCode : IcmpPred → Nat
  | .eq  => 32
  | .ne  => 33
  | .ugt => 34
  | .uge => 35
  | .ult => 36
  | .ule => 37
  | .sgt => 38
  | .sge => 39
  | .slt => 40
  | .sle => 41

inductive FloatBinOp where
  | add
  | sub
  | mul
  | div
  deriving DecidableEq, Repr, BEq, Inhabited

inductive IntBinOp where
  | add
  | sub
  | mul
  | udiv
  | shl
  | lshr
  | ashr
  | and
  | or
  | xor
  deriving DecidableEq, Repr, BEq, Inhabited

inductive CastOp where
  | fpToSi
  | uiToFp
  | siToFp
  | fpTrunc
  | fpExt
  | bitcast
  deriving DecidableEq, Repr, BEq, Inhabited

def CastOp.ofCode? : Nat → Option CastOp
  | 4  => some .fpToSi
  | 5  => some .uiToFp
  | 6  => some .siToFp
  | 7  => some .fpTrunc
  | 8  => some .fpExt
  | 11 => some .bitcast
  | _  => none

inductive TexType where
  | twoD
  | cube
  | volume
  | array2D
  deriving DecidableEq, Repr, BEq, Inhabited

def TexType.ofNat? : Nat → Option TexType
  | 0 => some .twoD
  | 1 => some .cube
  | 2 => some .volume
  | 3 => some .array2D
  | _ => none

inductive SampleKind where
  | plain
  | project
  | bias
  | grad
  | lod
  | fetch4
  deriving DecidableEq, Repr, BEq, Inhabited

def SampleKind.ofNat? : Nat → Option SampleKind
  | 0 => some .plain
  | 1 => some .project
  | 2 => some .bias
  | 3 => some .grad
  | 4 => some .lod
  | 5 => some .fetch4
  | _ => none

/-- Canonical key for opaque texture sample/gather oracle calls. -/
structure SampleKey where
  samplerIdx : Nat
  kind : SampleKind
  texType : TexType
  isDepth : Bool
  isShadow : Bool
  isHalf : Bool
  coord : VecVal
  biasOrLod : Option SVal
  ddx : Option VecVal
  ddy : Option VecVal
  shadowRef : Option SVal := none
  deriving DecidableEq, Repr, BEq

/-- Arbitrary deterministic oracle for floating-point ALU, transcendental,
    derivative, and texture operations. Proofs quantify over all `ExtOracle`
    instances satisfying `LawfulOracle`. -/
structure ExtOracle where
  fbin : FloatBinOp → Bool → F32Bits → F32Bits → F32Bits
  fdivArcp : F32Bits → F32Bits → F32Bits
  fneg : F32Bits → F32Bits
  fma : F32Bits → F32Bits → F32Bits → F32Bits
  fmin : F32Bits → F32Bits → F32Bits
  fmax : F32Bits → F32Bits → F32Bits
  fabs : F32Bits → F32Bits
  fsqrt : F32Bits → F32Bits
  frsq : F32Bits → F32Bits
  fexp2 : F32Bits → F32Bits
  flog2 : F32Bits → F32Bits
  fexp : F32Bits → F32Bits
  ffrc : F32Bits → F32Bits
  fsin : F32Bits → F32Bits
  fcos : F32Bits → F32Bits
  ffloor : F32Bits → F32Bits
  fround : F32Bits → F32Bits
  fsat : F32Bits → F32Bits
  fddx : F32Bits → F32Bits
  fddy : F32Bits → F32Bits
  fdot2 : F32Bits → F32Bits → F32Bits → F32Bits → F32Bits
  fdot3 : F32Bits → F32Bits → F32Bits → F32Bits → F32Bits → F32Bits → F32Bits
  fdot4 : F32Bits → F32Bits → F32Bits → F32Bits → F32Bits → F32Bits → F32Bits → F32Bits → F32Bits
  fcmp : FcmpPred → F32Bits → F32Bits → Bool
  fbin16 : FloatBinOp → Bool → F16Bits → F16Bits → F16Bits
  fneg16 : F16Bits → F16Bits
  fabs16 : F16Bits → F16Bits
  fsat16 : F16Bits → F16Bits
  fmin16 : F16Bits → F16Bits → F16Bits
  fmax16 : F16Bits → F16Bits → F16Bits
  fma16 : F16Bits → F16Bits → F16Bits → F16Bits
  fdot2_16 : F16Bits → F16Bits → F16Bits → F16Bits → F16Bits
  fdot3_16 : F16Bits → F16Bits → F16Bits → F16Bits → F16Bits → F16Bits → F16Bits
  fdot4_16 : F16Bits → F16Bits → F16Bits → F16Bits → F16Bits → F16Bits → F16Bits → F16Bits → F16Bits
  fcmp16 : FcmpPred → F16Bits → F16Bits → Bool
  fpTrunc : F32Bits → F16Bits
  fpExt : F16Bits → F32Bits
  fpToSi : F32Bits → UInt32
  siToFp : UInt32 → F32Bits
  uiToFp : UInt32 → F32Bits
  isGe1e6 : F32Bits → Bool
  isNonNeg : F32Bits → Bool
  isLeOne : F32Bits → Bool
  sampleTex : SampleKey → VecVal
  texWidth : Nat → Bool → UInt32
  texHeight : Nat → Bool → UInt32

/-- Strict D3D9 `RCP(x)` semantics: `±0 -> +FLT_MAX`, overflow clamped to `±FLT_MAX`. -/
def ExtOracle.rcpStrict (O : ExtOracle) (x : F32Bits) : F32Bits :=
  let raw := O.fbin .div false bitsOneF32 x
  let clampedHi := if O.fcmp .ogt raw bitsFltMaxF32 then bitsFltMaxF32 else raw
  let clamped := if O.fcmp .olt clampedHi bitsNegFltMaxF32 then bitsNegFltMaxF32 else clampedHi
  if O.fcmp .oeq x bitsZeroF32 then bitsFltMaxF32 else clamped

/-- Strict D3D9 `RSQ(x)` semantics: `x <= 0` or `NaN -> +FLT_MAX`, positive result clamped to `[0, +FLT_MAX]`. -/
def ExtOracle.rsqStrict (O : ExtOracle) (x : F32Bits) : F32Bits :=
  let isPos := O.fcmp .ogt x bitsZeroF32
  let safeX := if isPos then x else bitsOneF32
  let raw := O.frsq safeX
  let clampedHi := if O.fcmp .ogt raw bitsFltMaxF32 then bitsFltMaxF32 else raw
  let clamped := if O.fcmp .olt clampedHi bitsZeroF32 then bitsZeroF32 else clampedHi
  if isPos then clamped else bitsFltMaxF32

/-- Strict D3D9 `LOG2(x)` semantics: `x <= 0` or `NaN -> -FLT_MAX`, positive result clamped to `[-FLT_MAX, +FLT_MAX]`. -/
def ExtOracle.log2Strict (O : ExtOracle) (x : F32Bits) : F32Bits :=
  let isPos := O.fcmp .ogt x bitsZeroF32
  let safeX := if isPos then x else bitsOneF32
  let raw := O.flog2 safeX
  let clampedHi := if O.fcmp .ogt raw bitsFltMaxF32 then bitsFltMaxF32 else raw
  let clamped := if O.fcmp .olt clampedHi bitsNegFltMaxF32 then bitsNegFltMaxF32 else clampedHi
  if isPos then clamped else bitsNegFltMaxF32

/-- D3D9 `POW(a, b)` semantics with explicit zero-exponent guard (`POW(a, 0) = 1.0`). -/
def ExtOracle.powD3d9 (O : ExtOracle) (fm : Bool) (a b : F32Bits) : F32Bits :=
  let raw := O.fexp2 (O.fbin .mul fm b (O.flog2 a))
  if O.fcmp .oeq b bitsZeroF32 then bitsOneF32 else raw

/-- D3D9 `SGN(x)` semantics via ordered comparisons (`NaN -> 0`). -/
def ExtOracle.sgnD3d9 (O : ExtOracle) (x : F32Bits) : F32Bits :=
  let negPart := if O.fcmp .olt x bitsZeroF32 then O.fneg bitsOneF32 else bitsZeroF32
  if O.fcmp .ogt x bitsZeroF32 then bitsOneF32 else negPart

/-- D3D9 `SLT(a, b) = (a < b ? 1.0 : 0.0)`. -/
def ExtOracle.sltD3d9 (O : ExtOracle) (a b : F32Bits) : F32Bits :=
  if O.fcmp .olt a b then bitsOneF32 else bitsZeroF32

/-- D3D9 `SGE(a, b) = (a >= b ? 1.0 : 0.0)`. -/
def ExtOracle.sgeD3d9 (O : ExtOracle) (a b : F32Bits) : F32Bits :=
  if O.fcmp .oge a b then bitsOneF32 else bitsZeroF32

/-- D3D9 `CMP(a, b, c) = (a >= 0.0 ? b : c)`. -/
def ExtOracle.cmpD3d9 (O : ExtOracle) (a b c : F32Bits) : F32Bits :=
  if O.fcmp .oge a bitsZeroF32 then b else c

/-- D3D9 `CND(a, b, c) = (a > 0.5 ? b : c)`. -/
def ExtOracle.cndD3d9 (O : ExtOracle) (a b c : F32Bits) : F32Bits :=
  if O.fcmp .ogt a bitsHalfF32 then b else c

/-- D3D9 `LRP(a, b, c) = fma(b - c, a, c)`. -/
def ExtOracle.lrpD3d9 (O : ExtOracle) (fm : Bool) (a b c : F32Bits) : F32Bits :=
  O.fma (O.fbin .sub fm b c) a c

/-- D3D9 FP16 `SLT(a, b) = (a < b ? 1.0h : 0.0h)`. -/
def ExtOracle.slt16D3d9 (O : ExtOracle) (a b : F16Bits) : F16Bits :=
  if O.fcmp16 .olt a b then bitsOneF16 else bitsZeroF16

/-- D3D9 FP16 `SGE(a, b) = (a >= b ? 1.0h : 0.0h)`. -/
def ExtOracle.sge16D3d9 (O : ExtOracle) (a b : F16Bits) : F16Bits :=
  if O.fcmp16 .oge a b then bitsOneF16 else bitsZeroF16

/-- D3D9 FP16 `CMP(a, b, c) = (a >= 0.0h ? b : c)`. -/
def ExtOracle.cmp16D3d9 (O : ExtOracle) (a b c : F16Bits) : F16Bits :=
  if O.fcmp16 .oge a bitsZeroF16 then b else c

/-- D3D9 FP16 `CND(a, b, c) = (a > 0.5h ? b : c)`. -/
def ExtOracle.cnd16D3d9 (O : ExtOracle) (a b c : F16Bits) : F16Bits :=
  if O.fcmp16 .ogt a bitsHalfF16 then b else c

/-- D3D9 FP16 `LRP(a, b, c) = fma16(b - c, a, c)`. -/
def ExtOracle.lrp16D3d9 (O : ExtOracle) (fm : Bool) (a b c : F16Bits) : F16Bits :=
  O.fma16 (O.fbin16 .sub fm b c) a c

/-- Exact mathematical identities assumed of `ExtOracle` by AIR lowering.
    Nothing else is constrained (e.g., rounding, ULP, NaN payload, fast-math
    reassociation outside these identities remain fully abstract). -/
structure LawfulOracle (O : ExtOracle) : Prop where
  fsub_negZero : ∀ fm x, O.fbin .sub fm bitsNegZeroF32 x = O.fneg x
  fsub16_negZero : ∀ fm x, O.fbin16 .sub fm bitsNegZeroF16 x = O.fneg16 x
  exp_as_exp2 : ∀ fm x, O.fexp x = O.fexp2 (O.fbin .mul fm x bitsLog2EF32)
  pow_half : ∀ fm a, O.powD3d9 fm a bitsHalfF32 = O.fsqrt (O.fabs a)
  pow_neg_half : ∀ fm a, O.powD3d9 fm a bitsNegHalfF32 = O.frsq (O.fabs a)
  pow_neg_three_halves : ∀ fm a,
    let r := O.frsq (O.fabs a)
    O.powD3d9 fm a bitsNegThreeHalvesF32 = O.fbin .mul fm (O.fbin .mul fm r r) r
  pow_neg_three_halves_nofm : ∀ fm a,
    let r := O.frsq (O.fabs a)
    O.powD3d9 fm a bitsNegThreeHalvesF32 = O.fbin .mul false (O.fbin .mul false r r) r
  pow_nonzero_const : ∀ k, k ≠ bitsZeroF32 → k ≠ bitsNegZeroF32 →
    isNaNBits k = false → O.fcmp .oeq k bitsZeroF32 = false
  fast_rcp_ge1e6 : ∀ x, O.isGe1e6 x = true →
    O.fbin .div true bitsOneF32 x = O.rcpStrict x
  rcpStrict_arcp : ∀ x,
    let raw := O.fdivArcp bitsOneF32 x
    let clampedHi := if O.fcmp .ogt raw bitsFltMaxF32 then bitsFltMaxF32 else raw
    let clamped := if O.fcmp .olt clampedHi bitsNegFltMaxF32 then bitsNegFltMaxF32 else clampedHi
    (if O.fcmp .oeq x bitsZeroF32 then bitsFltMaxF32 else clamped) = O.rcpStrict x
  fast_rsq_ge1e6 : ∀ x, O.isGe1e6 x = true →
    O.frsq x = O.rsqStrict x
  fast_rsq_nonNeg_fmin : ∀ x, O.isNonNeg x = true →
    O.fmin (O.frsq x) bitsFltMaxF32 = O.rsqStrict x
  fast_log2_ge1e6 : ∀ x, O.isGe1e6 x = true →
    O.flog2 x = O.log2Strict x
  isGe1e6_const : ∀ b, f32BitsGe1e6 b = true → O.isGe1e6 b = true
  isNonNeg_const : ∀ b, f32BitsGe0 b = true → O.isNonNeg b = true
  isGe1e6_imp_nonNeg : ∀ x, O.isGe1e6 x = true → O.isNonNeg x = true
  isNonNeg_abs : ∀ x, O.isNonNeg (O.fabs x) = true
  isNonNeg_sat : ∀ x, O.isNonNeg (O.fsat x) = true
  isNonNeg_exp2 : ∀ x, O.isNonNeg (O.fexp2 x) = true
  isNonNeg_exp : ∀ x, O.isNonNeg (O.fexp x) = true
  isNonNeg_frc : ∀ x, O.isNonNeg (O.ffrc x) = true
  isNonNeg_sqrt : ∀ x, O.isNonNeg x = true → O.isNonNeg (O.fsqrt x) = true
  isNonNeg_rsq : ∀ x, O.isGe1e6 x = true → O.isNonNeg (O.frsq x) = true
  isNonNeg_rcpStrict : ∀ x, O.isGe1e6 x = true → O.isNonNeg (O.rcpStrict x) = true
  isNonNeg_mul_self : ∀ fm x, O.isNonNeg (O.fbin .mul fm x x) = true
  isNonNeg_mul : ∀ fm x y, O.isNonNeg x = true → O.isNonNeg y = true →
    O.isNonNeg (O.fbin .mul fm x y) = true
  isNonNeg_dot2_self : ∀ x0 x1, O.isNonNeg (O.fdot2 x0 x1 x0 x1) = true
  isNonNeg_dot3_self : ∀ x0 x1 x2, O.isNonNeg (O.fdot3 x0 x1 x2 x0 x1 x2) = true
  isNonNeg_dot4_self : ∀ x0 x1 x2 x3, O.isNonNeg (O.fdot4 x0 x1 x2 x3 x0 x1 x2 x3) = true
  fneg_absGe1e3 : ∀ b, f32BitsAbsGe1e3 b = true → f32BitsAbsGe1e3 (O.fneg b) = true
  fabs_absGe1e3 : ∀ b, f32BitsAbsGe1e3 b = true → f32BitsAbsGe1e3 (O.fabs b) = true
  isGe1e6_dot2_self : ∀ x0 x1,
    (f32BitsAbsGe1e3 x0 = true ∨ f32BitsAbsGe1e3 x1 = true) →
    O.isGe1e6 (O.fdot2 x0 x1 x0 x1) = true
  isGe1e6_dot3_self : ∀ x0 x1 x2,
    (f32BitsAbsGe1e3 x0 = true ∨ f32BitsAbsGe1e3 x1 = true ∨ f32BitsAbsGe1e3 x2 = true) →
    O.isGe1e6 (O.fdot3 x0 x1 x2 x0 x1 x2) = true
  isGe1e6_dot4_self : ∀ x0 x1 x2 x3,
    (f32BitsAbsGe1e3 x0 = true ∨ f32BitsAbsGe1e3 x1 = true ∨ f32BitsAbsGe1e3 x2 = true ∨
      f32BitsAbsGe1e3 x3 = true) →
    O.isGe1e6 (O.fdot4 x0 x1 x2 x3 x0 x1 x2 x3) = true
  isNonNeg_add : ∀ fm x y, O.isNonNeg x = true → O.isNonNeg y = true →
    O.isNonNeg (O.fbin .add fm x y) = true
  isNonNeg_max_left : ∀ x y, O.isNonNeg x = true → O.isNonNeg (O.fmax x y) = true
  isNonNeg_max_right : ∀ x y, O.isNonNeg y = true → O.isNonNeg (O.fmax x y) = true
  isNonNeg_min : ∀ x y, O.isNonNeg x = true → O.isNonNeg y = true →
    O.isNonNeg (O.fmin x y) = true
  isGe1e6_max_left : ∀ x y, O.isGe1e6 x = true → O.isGe1e6 (O.fmax x y) = true
  isGe1e6_max_right : ∀ x y, O.isGe1e6 y = true → O.isGe1e6 (O.fmax x y) = true
  isGe1e6_min : ∀ x y, O.isGe1e6 x = true → O.isGe1e6 y = true →
    O.isGe1e6 (O.fmin x y) = true
  isGe1e6_add_left : ∀ fm x y, O.isGe1e6 x = true → O.isNonNeg y = true →
    O.isGe1e6 (O.fbin .add fm x y) = true
  isGe1e6_add_right : ∀ fm x y, O.isNonNeg x = true → O.isGe1e6 y = true →
    O.isGe1e6 (O.fbin .add fm x y) = true
  isGe1e6_fma_ge : ∀ x y z, O.isNonNeg x = true → O.isNonNeg y = true →
    O.isGe1e6 z = true → O.isGe1e6 (O.fma x y z) = true
  isGe1e6_fma_self : ∀ x z, O.isGe1e6 z = true → O.isGe1e6 (O.fma x x z) = true
  isNonNeg_fma_ge : ∀ x y z, O.isNonNeg x = true → O.isNonNeg y = true →
    O.isNonNeg z = true → O.isNonNeg (O.fma x y z) = true
  isNonNeg_fma_self : ∀ x z, O.isNonNeg z = true → O.isNonNeg (O.fma x x z) = true
  round_round : ∀ x, O.fround (O.fround x) = O.fround x
  round_floor : ∀ x, O.fround (O.ffloor x) = O.ffloor x
  fpToSi_fround_fxcTrunc : ∀ fm (swapFma swapAdd : Bool) x,
    let frc := O.ffrc x
    let negFrc := O.fneg frc
    let flr := if swapAdd then O.fbin .add fm negFrc x else O.fbin .add fm x negFrc
    let nz := O.sltD3d9 negFrc frc
    let lt0 := O.sltD3d9 x (O.fneg x)
    let tr := if swapFma then O.fma nz lt0 flr else O.fma lt0 nz flr
    O.fpToSi (O.fround tr) = O.fpToSi x
  isLeOne_const : ∀ b, f32BitsLe1 b = true → O.isLeOne b = true
  isLeOne_sat : ∀ x, O.isLeOne (O.fsat x) = true
  isLeOne_frc : ∀ x, O.isLeOne (O.ffrc x) = true
  isLeOne_mul_unit01 : ∀ fm x y, O.isNonNeg x = true → O.isLeOne x = true →
    O.isNonNeg y = true → O.isLeOne y = true → O.isLeOne (O.fbin .mul fm x y) = true
  isLeOne_min_left : ∀ x y, O.isLeOne x = true → O.isLeOne (O.fmin x y) = true
  isLeOne_min_right : ∀ x y, O.isLeOne y = true → O.isLeOne (O.fmin x y) = true
  isLeOne_max : ∀ x y, O.isLeOne x = true → O.isLeOne y = true → O.isLeOne (O.fmax x y) = true
  isNonNeg_one_sub_leOne : ∀ fm y, O.isLeOne y = true →
    O.isNonNeg (O.fbin .sub fm bitsOneF32 y) = true
  isLeOne_one_sub_nonNeg : ∀ fm y, O.isNonNeg y = true →
    O.isLeOne (O.fbin .sub fm bitsOneF32 y) = true
  isNonNeg_lrp : ∀ fm t b c, O.isNonNeg t = true → O.isLeOne t = true →
    O.isNonNeg b = true → O.isNonNeg c = true → O.isNonNeg (O.lrpD3d9 fm t b c) = true
  isGe1e6_lrp : ∀ fm t b c, O.isNonNeg t = true → O.isLeOne t = true →
    O.isGe1e6 b = true → O.isGe1e6 c = true → O.isGe1e6 (O.lrpD3d9 fm t b c) = true
  isLeOne_lrp : ∀ fm t b c, O.isNonNeg t = true → O.isLeOne t = true →
    O.isLeOne b = true → O.isLeOne c = true → O.isLeOne (O.lrpD3d9 fm t b c) = true

/-- Concrete zero-returning witness proving `LawfulOracle` is satisfiable (F13). -/
def lawfulOracleWitness : ExtOracle where
  fbin op _ _ b := match op with | .sub => b | _ => 0
  fdivArcp _ _ := 0
  fneg b := b
  fma _ _ _ := 0
  fmin _ _ := 0
  fmax _ _ := 0
  fabs b := b
  fsqrt _ := 0
  frsq _ := 0
  fexp2 _ := 0
  flog2 _ := 0
  fexp _ := 0
  ffrc _ := 0
  fsin _ := 0
  fcos _ := 0
  ffloor _ := 0
  fround _ := 0
  fsat _ := 0
  fddx _ := 0
  fddy _ := 0
  fdot2 _ _ _ _ := 0
  fdot3 _ _ _ _ _ _ := 0
  fdot4 _ _ _ _ _ _ _ _ := 0
  fcmp p _ b := match p with | .ogt => b == 0 | _ => false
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
  fcmp16 p _ b := match p with | .ogt => b == 0 | _ => false
  fpTrunc _ := 0
  fpExt _ := 0
  fpToSi _ := 0
  siToFp _ := 0
  uiToFp _ := 0
  isGe1e6 _ := true
  isNonNeg _ := true
  isLeOne _ := true
  sampleTex _ := []
  texWidth _ _ := 0
  texHeight _ _ := 0

theorem lawfulOracle_inhabited : ∃ O : ExtOracle, LawfulOracle O := by
  refine ⟨lawfulOracleWitness, ?_⟩
  refine {
    fsub_negZero := fun _ _ => rfl
    fsub16_negZero := fun _ _ => rfl
    exp_as_exp2 := fun _ _ => rfl
    pow_half := fun _ _ => rfl
    pow_neg_half := fun _ _ => rfl
    pow_neg_three_halves := fun _ _ => rfl
    pow_neg_three_halves_nofm := fun _ _ => rfl
    pow_nonzero_const := fun _ _ _ _ => rfl
    fast_rcp_ge1e6 := fun _ _ => rfl
    rcpStrict_arcp := fun _ => rfl
    fast_rsq_ge1e6 := fun _ _ => rfl
    fast_rsq_nonNeg_fmin := fun _ _ => rfl
    fast_log2_ge1e6 := fun _ _ => rfl
    isGe1e6_const := fun _ _ => rfl
    isNonNeg_const := fun _ _ => rfl
    isGe1e6_imp_nonNeg := fun _ _ => rfl
    isNonNeg_abs := fun _ => rfl
    isNonNeg_sat := fun _ => rfl
    isNonNeg_exp2 := fun _ => rfl
    isNonNeg_exp := fun _ => rfl
    isNonNeg_frc := fun _ => rfl
    isNonNeg_sqrt := fun _ _ => rfl
    isNonNeg_rsq := fun _ _ => rfl
    isNonNeg_rcpStrict := fun _ _ => rfl
    isNonNeg_mul_self := fun _ _ => rfl
    isNonNeg_mul := fun _ _ _ _ _ => rfl
    isNonNeg_dot2_self := fun _ _ => rfl
    isNonNeg_dot3_self := fun _ _ _ => rfl
    isNonNeg_dot4_self := fun _ _ _ _ => rfl
    fneg_absGe1e3 := fun _ h => h
    fabs_absGe1e3 := fun _ h => h
    isGe1e6_dot2_self := fun _ _ _ => rfl
    isGe1e6_dot3_self := fun _ _ _ _ => rfl
    isGe1e6_dot4_self := fun _ _ _ _ _ => rfl
    isNonNeg_add := fun _ _ _ _ _ => rfl
    isNonNeg_max_left := fun _ _ _ => rfl
    isNonNeg_max_right := fun _ _ _ => rfl
    isNonNeg_min := fun _ _ _ _ => rfl
    isGe1e6_max_left := fun _ _ _ => rfl
    isGe1e6_max_right := fun _ _ _ => rfl
    isGe1e6_min := fun _ _ _ _ => rfl
    isGe1e6_add_left := fun _ _ _ _ _ => rfl
    isGe1e6_add_right := fun _ _ _ _ _ => rfl
    isGe1e6_fma_ge := fun _ _ _ _ _ _ => rfl
    isGe1e6_fma_self := fun _ _ _ => rfl
    isNonNeg_fma_ge := fun _ _ _ _ _ _ => rfl
    isNonNeg_fma_self := fun _ _ _ => rfl
    round_round := fun _ => rfl
    round_floor := fun _ => rfl
    fpToSi_fround_fxcTrunc := fun _ _ _ _ => rfl
    isLeOne_const := fun _ _ => rfl
    isLeOne_sat := fun _ => rfl
    isLeOne_frc := fun _ => rfl
    isLeOne_mul_unit01 := fun _ _ _ _ _ _ _ => rfl
    isLeOne_min_left := fun _ _ _ => rfl
    isLeOne_min_right := fun _ _ _ => rfl
    isLeOne_max := fun _ _ _ _ => rfl
    isNonNeg_one_sub_leOne := fun _ _ _ => rfl
    isLeOne_one_sub_nonNeg := fun _ _ _ => rfl
    isNonNeg_lrp := fun _ _ _ _ _ _ _ _ => rfl
    isGe1e6_lrp := fun _ _ _ _ _ _ _ _ => rfl
    isLeOne_lrp := fun _ _ _ _ _ _ _ _ => rfl
  }

/-- Exact signed 32-bit comparison helpers over `UInt32` (two's complement). -/
def i32ToInt (w : UInt32) : Int :=
  if w.toNat < 2147483648 then Int.ofNat w.toNat
  else Int.ofNat w.toNat - 4294967296

def intToI32 (n : Int) : UInt32 :=
  UInt32.ofNat (Int.toNat (n.emod 4294967296))

def evalIcmp (pred : IcmpPred) (a b : UInt32) : Bool :=
  match pred with
  | .eq  => a == b
  | .ne  => a != b
  | .ugt => a > b
  | .uge => a >= b
  | .ult => a < b
  | .ule => a <= b
  | .sgt => i32ToInt a > i32ToInt b
  | .sge => i32ToInt a >= i32ToInt b
  | .slt => i32ToInt a < i32ToInt b
  | .sle => i32ToInt a <= i32ToInt b

def evalAshr32 (a sh : UInt32) : UInt32 :=
  let s := sh.toNat % 32
  intToI32 (i32ToInt a / (2 ^ s : Int))

def evalIntBinOp (op : IntBinOp) (a b : UInt32) : UInt32 :=
  match op with
  | .add  => a + b
  | .sub  => a - b
  | .mul  => a * b
  | .udiv => if b == 0 then 0 else a / b
  | .shl  => a <<< (b &&& 31)
  | .lshr => a >>> (b &&& 31)
  | .ashr => evalAshr32 a b
  | .and  => a &&& b
  | .or   => a ||| b
  | .xor  => a ^^^ b

def clampI32Range (val lo hi : UInt32) : UInt32 :=
  let lowClamped := if evalIcmp .slt val lo then lo else val
  if evalIcmp .sgt lowClamped hi then hi else lowClamped

/-- Exact VS direct bank mapping (`dxmt9_vs_const_banks.hpp`):
    - regs `0..31`: 4 banks of 8 regs each (banks `0..3`)
    - regs `32..255`: 7 banks of 32 regs each (banks `4..10`). -/
def vsDirectBankForReg (reg : UInt32) : UInt32 :=
  if reg < 32 then reg >>> 3 else (reg >>> 5) + 3

def vsDirectBankLocalOffset (reg : UInt32) : UInt32 :=
  if reg < 32 then reg &&& 7 else reg &&& 31

def vsDirectBankBaseReg (bank : UInt32) : UInt32 :=
  if bank < 4 then bank * 8 else (bank - 3) * 32

def directBankBaseReg (isVs : Bool) (bi : UInt32) : UInt32 :=
  if isVs then vsDirectBankBaseReg bi else bi * 32

theorem vsDirectBankForReg_lt_11 (reg : UInt32) (h : reg.toNat < 256) :
    (vsDirectBankForReg reg).toNat < 11 := by
  unfold vsDirectBankForReg
  have hbound : reg.toNat < 32 ∨ (32 ≤ reg.toNat ∧ reg.toNat < 256) := by omega
  rcases hbound with hlt | ⟨hge, hlt256⟩
  · have hcmp : reg < 32 := hlt
    simp only [hcmp, ↓reduceIte, UInt32.toNat_shiftRight]
    change (reg.toNat >>> 3) < 11
    rw [Nat.shiftRight_eq_div_pow]
    omega
  · have hcmp : ¬(reg < 32) := by change ¬(reg.toNat < 32); omega
    simp only [hcmp, ↓reduceIte, UInt32.toNat_add, UInt32.toNat_shiftRight]
    change (reg.toNat >>> 5 + 3) % 4294967296 < 11
    rw [Nat.shiftRight_eq_div_pow]
    omega

theorem psDirectBank_bitvec_roundtrip (reg : UInt32) (h : reg.toNat < 256) :
    (reg >>> 5) * 32 + (reg &&& 31) = reg := by
  apply UInt32.toNat_inj.mp
  simp only [UInt32.toNat_add, UInt32.toNat_mul, UInt32.toNat_shiftRight, UInt32.toNat_and]
  change (reg.toNat >>> 5 * 32 % 4294967296 + (reg.toNat &&& 31)) % 4294967296 = reg.toNat
  have hand31 : reg.toNat &&& 31 = reg.toNat % 32 := Nat.and_two_pow_sub_one_eq_mod reg.toNat 5
  rw [Nat.shiftRight_eq_div_pow, hand31]
  omega

/-- Proved bit-vector bijection for the 11-bank VS constant split used in
    `dxmt9_shader_air_ops.cpp`. -/
theorem vsDirectBank_bitvec_roundtrip (reg : UInt32) (h : reg.toNat < 256) :
    vsDirectBankBaseReg (vsDirectBankForReg reg) + vsDirectBankLocalOffset reg = reg := by
  unfold vsDirectBankBaseReg vsDirectBankForReg vsDirectBankLocalOffset
  have hbound : reg.toNat < 32 ∨ (32 ≤ reg.toNat ∧ reg.toNat < 256) := by omega
  rcases hbound with hlt | ⟨hge, hlt256⟩
  · have hcmp : reg < 32 := hlt
    simp only [hcmp, ↓reduceIte]
    have hshift : (reg >>> 3) < 4 := by
      change (reg.toNat >>> 3) < 4
      rw [Nat.shiftRight_eq_div_pow]
      omega
    simp only [hshift, ↓reduceIte]
    apply UInt32.toNat_inj.mp
    simp only [UInt32.toNat_add, UInt32.toNat_mul, UInt32.toNat_shiftRight, UInt32.toNat_and]
    change (reg.toNat >>> 3 * 8 % 4294967296 + (reg.toNat &&& 7)) % 4294967296 = reg.toNat
    have hand7 : reg.toNat &&& 7 = reg.toNat % 8 := Nat.and_two_pow_sub_one_eq_mod reg.toNat 3
    rw [Nat.shiftRight_eq_div_pow, hand7]
    omega
  · have hcmp : ¬(reg < 32) := by
      change ¬(reg.toNat < 32)
      omega
    simp only [hcmp, ↓reduceIte]
    have hshift : ¬((reg >>> 5) + 3 < 4) := by
      change ¬(((reg.toNat >>> 5) + 3) % 4294967296 < 4)
      rw [Nat.shiftRight_eq_div_pow]
      omega
    simp only [hshift, ↓reduceIte]
    apply UInt32.toNat_inj.mp
    simp only [UInt32.toNat_add, UInt32.toNat_sub, UInt32.toNat_mul, UInt32.toNat_shiftRight,
               UInt32.toNat_and]
    change (((4294967296 - 3 + (reg.toNat >>> 5 + 3) % 4294967296) % 4294967296) * 32 % 4294967296 +
            (reg.toNat &&& 31)) % 4294967296 = reg.toNat
    have hand31 : reg.toNat &&& 31 = reg.toNat % 32 := Nat.and_two_pow_sub_one_eq_mod reg.toNat 5
    rw [Nat.shiftRight_eq_div_pow, hand31]
    omega

/-- Exact boolean-XOR identity used for `UnaryKind::Not`. -/
theorem xor_true_eq_not (b : Bool) : xor b true = !b := by
  cases b <;> rfl

/-- Exact bit extraction identity used for `LoadConstBool`. -/
theorem constBoolMask_bit_extract (mask : UInt32) (k : UInt32) (hk : k.toNat < 32) :
    (((mask >>> (k &&& 31)) &&& 1) != 0) = mask.toNat.testBit k.toNat := by
  have hmod : (k &&& 31).toNat = k.toNat := by
    simp only [UInt32.toNat_and]
    change k.toNat &&& 31 = k.toNat
    rw [Nat.and_two_pow_sub_one_eq_mod k.toNat 5]
    exact Nat.mod_eq_of_lt hk
  have hbitNat : ((mask >>> (k &&& 31)) &&& 1).toNat = (mask.toNat / 2 ^ k.toNat) % 2 := by
    simp only [UInt32.toNat_and, UInt32.toNat_shiftRight, hmod]
    have hkmod : k.toNat % 32 = k.toNat := Nat.mod_eq_of_lt hk
    change (mask.toNat >>> (k.toNat % 32)) &&& 1 = (mask.toNat / 2 ^ k.toNat) % 2
    rw [hkmod, Nat.shiftRight_eq_div_pow, Nat.and_one_is_mod]
  rw [Nat.testBit_eq_decide_div_mod_eq]
  by_cases h1 : (mask.toNat / 2 ^ k.toNat) % 2 = 1
  · have heq : ((mask >>> (k &&& 31)) &&& 1) = 1 :=
      UInt32.toNat_inj.mp (by rw [hbitNat, h1]; rfl)
    simp [heq, h1]
  · have h0 : (mask.toNat / 2 ^ k.toNat) % 2 = 0 := by omega
    have heq : ((mask >>> (k &&& 31)) &&& 1) = 0 :=
      UInt32.toNat_inj.mp (by rw [hbitNat, h0]; rfl)
    simp [heq, h1]

/-- Observable final result of running a shader module on a `RuntimeEnv`. -/
structure FinalObs where
  outputs : List (Nat × VecVal)
  discarded : Bool
  deriving DecidableEq, Repr, BEq

inductive EvalResult where
  | done (obs : FinalObs)
  | outOfFuel
  | err (msg : String)
  deriving DecidableEq, Repr, BEq

end Dxmt9AirValidator
