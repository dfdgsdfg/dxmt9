/-!
# `_pp` Selective FP16 Narrowing Policy SSOT (`Dxmt9Semantics.PpNarrowPolicy`)

Pure, total decision kernels shared unidirectionally by:
1. `Dxmt9MslValidator.PpNarrowValidator` (Lean proof & executable validator), and
2. `src/dxmt9/shader/generated/dxmt9_pp_narrow_tables.generated.hpp`
   (kernel-extracted C++23 `constexpr` header consumed by
   `src/dxmt9/shader/runtime_abi/dxmt9_shader_pp_narrow.cpp`).

Ordinals match `dxmt9::ir::{UnaryKind, BinaryKind, TernaryKind}` and
`Dxmt9AirValidator.IrLang.{UnaryKind, BinaryKind, TernaryKind}.ofNat?`.
-/

namespace Dxmt9Semantics.PpNarrowPolicy

-- ============================================================================
-- 1. Op Classification Predicates
-- ============================================================================

def ppIsFp16SafeUnaryOrd (op : Nat) : Bool :=
  op == 0 || op == 1 || op == 13

def ppIsFp16SafeBinaryOrd (op : Nat) : Bool :=
  op == 0 || op == 1 || op == 2 || op == 4 || op == 5 ||
  op == 7 || op == 8 || op == 15 || op == 16 || op == 17 || op == 18

def ppIsFp16SafeTernaryOrd (op : Nat) : Bool :=
  op <= 5

def ppIsCmpBinaryOrd (op : Nat) : Bool :=
  op >= 9 && op <= 14

def ppIsPrecisionHazardUnaryOrd (op : Nat) : Bool :=
  (op >= 2 && op <= 12) || (op >= 14 && op <= 16) || op == 19 || op == 20

def ppIsPrecisionHazardBinaryOrd (op : Nat) : Bool :=
  op == 3 || op == 6

def ppIsUnboundedUnaryOrd (op : Nat) : Bool :=
  op == 2 || op == 3 || op == 5 || op == 10

def ppIsUnboundedBinaryOrd (op : Nat) : Bool :=
  op == 3 || op == 6

def ppIsRangeClampUnaryOrd (op : Nat) : Bool :=
  op == 13

def ppIsRangeClampBinaryOrd (op : Nat) : Bool :=
  op == 7 || op == 8

-- ============================================================================
-- 2. Lane-Aware Backward Hazard Propagation Masks
-- ============================================================================

def ppUnaryBackpropMask (op m : Nat) : Nat :=
  let m4 := m &&& 0xf
  if m4 == 0 then 0
  else if op == 0 || op == 1 || op == 13 || op == 17 || op == 18 then m4
  else 0xf

def ppBinaryBackpropMask (op m : Nat) : Nat :=
  let m4 := m &&& 0xf
  if m4 == 0 then 0
  else if op == 0 || op == 1 || op == 2 || op == 4 || op == 5 || op == 7 || op == 8 then m4
  else if op == 15 then 0x3
  else if op == 16 || op == 18 then 0x7
  else 0xf

structure PpTernaryBackpropMasks where
  aMask : Nat
  bMask : Nat
  cMask : Nat
  deriving DecidableEq, Repr, BEq, Inhabited

def ppTernaryBackpropMasks (op m : Nat) : PpTernaryBackpropMasks :=
  let m4 := m &&& 0xf
  if m4 == 0 then ⟨0, 0, 0⟩
  else if op == 5 then ⟨0xf, m4, m4⟩
  else if op == 4 then ⟨0x3, 0x3, 0x1⟩
  else ⟨m4, m4, m4⟩

def ppWriteMaskMergeBackpropBase (m wm : Nat) : Nat :=
  (m &&& 0xf) &&& (0xf ^^^ (wm &&& 0xf))

def ppWriteMaskMergeBackpropVal (m wm : Nat) : Nat :=
  (m &&& 0xf) &&& (wm &&& 0xf)

def ppSwizzleBackpropMask (m l0 l1 l2 l3 outLanes : Nat) : Nat :=
  let m4 := m &&& 0xf
  let b0 := if 0 < outLanes && (m4 &&& 1) != 0 then 1 <<< (l0 &&& 3) else 0
  let b1 := if 1 < outLanes && (m4 &&& 2) != 0 then 1 <<< (l1 &&& 3) else 0
  let b2 := if 2 < outLanes && (m4 &&& 4) != 0 then 1 <<< (l2 &&& 3) else 0
  let b3 := if 3 < outLanes && (m4 &&& 8) != 0 then 1 <<< (l3 &&& 3) else 0
  b0 ||| b1 ||| b2 ||| b3

def ppExtractLaneBackpropMask (m lane : Nat) : Nat :=
  if (m &&& 0xf) == 0 then 0 else 1 <<< (lane &&& 3)

-- ============================================================================
-- 3. Half-Sample & Closed Boundary Action ADT
-- ============================================================================

def ppSampleHalfEligible
    (hasFusedTile isHalfSafe isDepth isShadow isFetch4TwoD : Bool) : Bool :=
  hasFusedTile || (isHalfSafe && !isDepth && !isShadow && !isFetch4TwoD)

def ppCanElidePreCastF32ToF16 (isCastF32ToF16 srcNarrowed : Bool) : Bool :=
  isCastF32ToF16 && srcNarrowed

inductive PpBoundaryAction where
  | keep
  | cloneExactF16Literal
  | insertCastF32ToF16
  | insertCastF16ToF32
  deriving DecidableEq, Repr, BEq, Inhabited

def ppResolveBoundaryAction
    (haveIsF16 wantIsF16 isExactF16Const : Bool) : PpBoundaryAction :=
  if haveIsF16 == wantIsF16 then .keep
  else if wantIsF16 then
    if isExactF16Const then .cloneExactF16Literal
    else .insertCastF32ToF16
  else .insertCastF16ToF32

def ppBoundaryActionInsertsCast (act : PpBoundaryAction) : Bool :=
  match act with
  | .insertCastF32ToF16 => true
  | .insertCastF16ToF32 => true
  | .keep => false
  | .cloneExactF16Literal => false

-- ============================================================================
-- 4. Core Soundness & Non-Interference Theorems
-- ============================================================================

theorem ppSafeUnary_disjoint_hazard (op : Nat) :
    (ppIsFp16SafeUnaryOrd op && ppIsPrecisionHazardUnaryOrd op) = false := by
  unfold ppIsFp16SafeUnaryOrd ppIsPrecisionHazardUnaryOrd
  by_cases h0 : op = 0
  · simp [h0]
  · by_cases h1 : op = 1
    · simp [h1]
    · by_cases h13 : op = 13
      · simp [h13]
      · simp [h0, h1, h13]

theorem ppSafeBinary_disjoint_hazard (op : Nat) :
    (ppIsFp16SafeBinaryOrd op && ppIsPrecisionHazardBinaryOrd op) = false := by
  unfold ppIsFp16SafeBinaryOrd ppIsPrecisionHazardBinaryOrd
  by_cases h3 : op = 3 <;> by_cases h6 : op = 6 <;> simp_all

theorem ppSafeUnary_disjoint_unbounded (op : Nat) :
    (ppIsFp16SafeUnaryOrd op && ppIsUnboundedUnaryOrd op) = false := by
  unfold ppIsFp16SafeUnaryOrd ppIsUnboundedUnaryOrd
  by_cases h0 : op = 0 <;> by_cases h1 : op = 1 <;> by_cases h13 : op = 13 <;> simp_all

theorem ppSafeBinary_disjoint_unbounded (op : Nat) :
    (ppIsFp16SafeBinaryOrd op && ppIsUnboundedBinaryOrd op) = false := by
  unfold ppIsFp16SafeBinaryOrd ppIsUnboundedBinaryOrd
  by_cases h3 : op = 3 <;> by_cases h6 : op = 6 <;> simp_all

theorem ppWriteMaskMergeBackprop_disjoint_and_partition (m wm : Nat) :
    (ppWriteMaskMergeBackpropBase m wm &&& ppWriteMaskMergeBackpropVal m wm) = 0 ∧
    (ppWriteMaskMergeBackpropBase m wm ||| ppWriteMaskMergeBackpropVal m wm) = (m &&& 0xf) := by
  unfold ppWriteMaskMergeBackpropBase ppWriteMaskMergeBackpropVal
  constructor
  · apply Nat.eq_of_testBit_eq; intro i
    simp only [Nat.testBit_and, Nat.testBit_xor, Nat.zero_testBit]
    cases Nat.testBit m i <;> cases Nat.testBit wm i <;> cases Nat.testBit 15 i <;> rfl
  · apply Nat.eq_of_testBit_eq; intro i
    simp [Nat.testBit_and, Nat.testBit_or, Nat.testBit_xor]
    by_cases hi : i < 4
    · have h15 : Nat.testBit 15 i = true := by
        have : ∀ k : Fin 4, Nat.testBit 15 k.val = true := by decide
        exact this ⟨i, hi⟩
      rw [h15]
      cases Nat.testBit m i <;> cases Nat.testBit wm i <;> rfl
    · have h15 : Nat.testBit 15 i = false :=
        Nat.testBit_lt_two_pow (Nat.lt_of_lt_of_le (by decide : 15 < 2 ^ 4)
          (Nat.pow_le_pow_right (by decide) (Nat.le_of_not_lt hi)))
      rw [h15]
      simp

theorem ppSwizzleBackpropMask_zero_on_empty (l0 l1 l2 l3 outLanes : Nat) :
    ppSwizzleBackpropMask 0 l0 l1 l2 l3 outLanes = 0 := by
  simp [ppSwizzleBackpropMask]

theorem ppResolveBoundaryAction_exactF16_zero_cast :
    ppResolveBoundaryAction false true true = .cloneExactF16Literal ∧
    ppBoundaryActionInsertsCast (ppResolveBoundaryAction false true true) = false := by
  decide

theorem ppResolveBoundaryAction_same_scalar_keep (isF16 isExact : Bool) :
    ppResolveBoundaryAction isF16 isF16 isExact = .keep ∧
    ppBoundaryActionInsertsCast (ppResolveBoundaryAction isF16 isF16 isExact) = false := by
  cases isF16 <;> cases isExact <;> decide

theorem ppResolveBoundaryAction_f16_to_f32_never_clones (isExact : Bool) :
    ppResolveBoundaryAction true false isExact = .insertCastF16ToF32 := by
  cases isExact <;> rfl

theorem ppSampleHalfEligible_rejects_depth_and_shadow
    (isHalfSafe isShadow isFetch4TwoD : Bool) :
    ppSampleHalfEligible false isHalfSafe true isShadow isFetch4TwoD = false ∧
    ppSampleHalfEligible false isHalfSafe false true isFetch4TwoD = false := by
  cases isHalfSafe <;> cases isShadow <;> cases isFetch4TwoD <;> decide

theorem ppCanElidePreCast_requires_narrowed_src (isCast : Bool) :
    ppCanElidePreCastF32ToF16 isCast false = false ∧
    ppCanElidePreCastF32ToF16 false true = false := by
  cases isCast <;> decide

end Dxmt9Semantics.PpNarrowPolicy
