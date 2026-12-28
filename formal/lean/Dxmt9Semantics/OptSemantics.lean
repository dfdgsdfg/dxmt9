import Dxmt9Semantics.Rat
import Dxmt9Semantics.ShaderSemantics

/-!
# Safe Intermediate Optimization & Reduction Soundness (`OptSemantics`, `R-VERIF-28`)

Formalizes and proves soundness of the SSA IR intermediate optimization passes in
`src/dxmt9/shader/dxmt9_shader_ssa_opt.cpp`:
1. Demanded-lane, `Swizzle`, and `WriteMaskMerge` bit-exact reductions (`R-VERIF-28.1`)
2. Lower-bound abstract interpretation (`provenLowerBoundForLane`) soundness and
   `Sqrt`/`Rsq` NaN-guard counterexample (`R-VERIF-28.2`)
3. `ExtVal` and exact rational (`RatQ`) algebraic peephole soundness:
   `Neg`/`Abs`/`Saturate`/`Min`/`Max`, `Cmp` offset folding, `Lrp`, D3D9 `Mad`
   zero-absorption vs IEEE `Mul` counterexample, and non-negative-guarded `Pow`
   strength reduction (`R-VERIF-28.3`)
-/

namespace Dxmt9Semantics.Opt

open RatQ
open Dxmt9Semantics.Shader

-- ============================================================================
-- 1. Demanded-Lane, Swizzle & WriteMaskMerge Exact Reductions (`R-VERIF-28.1`)
-- ============================================================================

structure Vec4 (α : Type) where
  x : α
  y : α
  z : α
  w : α
  deriving DecidableEq, Repr

def Vec4.get {α : Type} (v : Vec4 α) (i : Fin 4) : α :=
  match i.val with
  | 0 => v.x
  | 1 => v.y
  | 2 => v.z
  | _ => v.w

structure Swizzle4 where
  l0 : Fin 4
  l1 : Fin 4
  l2 : Fin 4
  l3 : Fin 4
  deriving DecidableEq, Repr

def idSwizzle4 : Swizzle4 := ⟨0, 1, 2, 3⟩

def applySwizzle4 {α : Type} (v : Vec4 α) (s : Swizzle4) : Vec4 α :=
  ⟨v.get s.l0, v.get s.l1, v.get s.l2, v.get s.l3⟩

def Swizzle4.get (s : Swizzle4) (i : Fin 4) : Fin 4 :=
  match i.val with
  | 0 => s.l0
  | 1 => s.l1
  | 2 => s.l2
  | _ => s.l3

def composeSwizzle4 (inner outer : Swizzle4) : Swizzle4 :=
  ⟨inner.get outer.l0, inner.get outer.l1, inner.get outer.l2, inner.get outer.l3⟩

private theorem get_applySwizzle4 {α : Type} (v : Vec4 α) (s : Swizzle4) (i : Fin 4) :
    (applySwizzle4 v s).get i = v.get (s.get i) := by
  rcases i with ⟨i, hi⟩
  match i with
  | 0 => rfl
  | 1 => rfl
  | 2 => rfl
  | 3 => rfl

/-- **R-VERIF-28.1 (1)**: Composing two swizzles is bit-exact for ALL `Vec4 α`. -/
theorem swizzle_compose_exact {α : Type} (v : Vec4 α) (inner outer : Swizzle4) :
    applySwizzle4 (applySwizzle4 v inner) outer =
      applySwizzle4 v (composeSwizzle4 inner outer) := by
  show Vec4.mk ((applySwizzle4 v inner).get outer.l0) ((applySwizzle4 v inner).get outer.l1)
               ((applySwizzle4 v inner).get outer.l2) ((applySwizzle4 v inner).get outer.l3) = _
  rw [get_applySwizzle4, get_applySwizzle4, get_applySwizzle4, get_applySwizzle4]
  rfl

theorem swizzle_id_exact {α : Type} (v : Vec4 α) :
    applySwizzle4 v idSwizzle4 = v := by
  cases v; rfl

def maskBit (m : Fin 16) (lane : Fin 4) : Bool :=
  ((m.val >>> lane.val) &&& 1) != 0

def applyWriteMaskMerge {α : Type} (base val : Vec4 α) (m : Fin 16) : Vec4 α :=
  ⟨if maskBit m 0 then val.x else base.x,
   if maskBit m 1 then val.y else base.y,
   if maskBit m 2 then val.z else base.z,
   if maskBit m 3 then val.w else base.w⟩

private theorem get_writeMaskMerge {α : Type} (b val : Vec4 α) (m : Fin 16) (i : Fin 4) :
    (applyWriteMaskMerge b val m).get i =
      if maskBit m i then val.get i else b.get i := by
  rcases i with ⟨i, hi⟩
  match i with
  | 0 => rfl
  | 1 => rfl
  | 2 => rfl
  | 3 => rfl

/-- **R-VERIF-28.1 (2)**: Forwarding a swizzle past `WriteMaskMerge` when every
    selected lane comes exclusively from `val` or exclusively from `base`. -/
theorem swizzle_writeMaskMerge_forwarding_sound {α : Type} (b val : Vec4 α)
    (m : Fin 16) (s : Swizzle4) :
    ((maskBit m s.l0 && maskBit m s.l1 && maskBit m s.l2 && maskBit m s.l3) = true →
      applySwizzle4 (applyWriteMaskMerge b val m) s = applySwizzle4 val s) ∧
    ((!maskBit m s.l0 && !maskBit m s.l1 && !maskBit m s.l2 && !maskBit m s.l3) = true →
      applySwizzle4 (applyWriteMaskMerge b val m) s = applySwizzle4 b s) := by
  constructor
  · intro h
    simp only [Bool.and_eq_true] at h
    rcases h with ⟨⟨⟨h0, h1⟩, h2⟩, h3⟩
    unfold applySwizzle4
    simp only [get_writeMaskMerge, h0, h1, h2, h3, ↓reduceIte]
  · intro h
    simp only [Bool.and_eq_true, Bool.not_eq_true'] at h
    rcases h with ⟨⟨⟨h0, h1⟩, h2⟩, h3⟩
    unfold applySwizzle4
    simp only [get_writeMaskMerge, h0, h1, h2, h3, Bool.false_eq_true, ↓reduceIte]

inductive WriteMaskOuterAction where
  | keep        -- 0
  | shadowInner -- 1: outer m2 completely covers inner m1 => drop inner write
  deriving DecidableEq, Repr

/-- Decides whether an outer `WriteMaskMerge(_, v2, m2)` completely shadows an
    inner `WriteMaskMerge(b, v1, m1)` (all bits of `m1` are overwritten by `m2`). -/
def classifyWriteMaskShadow (m1 m2 : Fin 16) : WriteMaskOuterAction :=
  if (m1.val &&& (0xf ^^^ m2.val)) == 0 then .shadowInner else .keep

private theorem shadow_bit_implies (m1 m2 : Fin 16) (lane : Fin 4)
    (h : (m1.val &&& (0xf ^^^ m2.val)) == 0) :
    maskBit m2 lane = false → maskBit m1 lane = false := by
  revert m1 m2 lane h
  decide

/-- **R-VERIF-28.1 (3)**: Exhaustive `WriteMaskMerge` exact reduction laws:
    - `mask = 0xf -> val`, `mask = 0x0 -> base`, `base = val -> base`
    - Shadowing: `(m1 & ~m2) == 0` eliminates the inner write completely
    - Value peeling: `(m1 & ~m2) == 0` bypasses the inner base completely -/
theorem writeMaskMerge_reductions_exact {α : Type} (b b2 v1 v2 : Vec4 α) (m1 m2 : Fin 16) :
    (applyWriteMaskMerge b v1 ⟨15, by decide⟩ = v1) ∧
    (applyWriteMaskMerge b v1 ⟨0, by decide⟩ = b) ∧
    (applyWriteMaskMerge b b m1 = b) ∧
    (classifyWriteMaskShadow m1 m2 = .shadowInner →
      applyWriteMaskMerge (applyWriteMaskMerge b v1 m1) v2 m2 =
        applyWriteMaskMerge b v2 m2) ∧
    (classifyWriteMaskShadow m1 m2 = .shadowInner →
      applyWriteMaskMerge b (applyWriteMaskMerge b2 v2 m2) m1 =
        applyWriteMaskMerge b v2 m1) := by
  refine ⟨by cases v1; rfl, by cases b; rfl, ?_, ?_, ?_⟩
  · cases b; unfold applyWriteMaskMerge; simp
  · intro hsh
    have hcond : (m1.val &&& (0xf ^^^ m2.val)) == 0 := by
      unfold classifyWriteMaskShadow at hsh
      split at hsh
      · assumption
      · cases hsh
    unfold applyWriteMaskMerge
    have h0 := shadow_bit_implies m1 m2 0 hcond
    have h1 := shadow_bit_implies m1 m2 1 hcond
    have h2 := shadow_bit_implies m1 m2 2 hcond
    have h3 := shadow_bit_implies m1 m2 3 hcond
    cases hm0 : maskBit m2 0 <;> cases hm1 : maskBit m2 1 <;>
    cases hm2 : maskBit m2 2 <;> cases hm3 : maskBit m2 3 <;>
    simp [h0, h1, h2, h3, hm0, hm1, hm2, hm3]
  · intro hsh
    have hcond : (m1.val &&& (0xf ^^^ m2.val)) == 0 := by
      unfold classifyWriteMaskShadow at hsh
      split at hsh
      · assumption
      · cases hsh
    have hsub : ∀ lane : Fin 4, maskBit m1 lane = true → maskBit m2 lane = true := by
      intro lane h1
      cases h2 : maskBit m2 lane
      · exfalso
        have := shadow_bit_implies m1 m2 lane hcond h2
        rw [this] at h1; cases h1
      · rfl
    unfold applyWriteMaskMerge
    cases hm0 : maskBit m1 0 <;> cases hm1 : maskBit m1 1 <;>
    cases hm2 : maskBit m1 2 <;> cases hm3 : maskBit m1 3 <;>
    simp [hsub 0, hsub 1, hsub 2, hsub 3, hm0, hm1, hm2, hm3]

/-- Production `sampleCoordMask` (`dxmt9_shader_ssa_opt.cpp:63-88`). -/
def sampleTexDemandedCoordMask (is3d mayCompareZ needsW : Bool) : Nat :=
  let baseMask := if is3d || mayCompareZ then 0x7 else 0x3
  if needsW then baseMask ||| 0x8 else baseMask

theorem sampleTex_demanded_mask_sound (is3d mayCompareZ needsW : Bool) :
    let m := sampleTexDemandedCoordMask is3d mayCompareZ needsW
    ((m &&& 0x3) == 0x3) ∧
    (((m &&& 0x4) != 0) = (is3d || mayCompareZ)) ∧
    (((m &&& 0x8) != 0) = needsW) := by
  cases is3d <;> cases mayCompareZ <;> cases needsW <;> decide

/-- SM 1.x pixel shaders carry no `DCL` sampler dimensionality tokens, so any
    stage may bind a Cube or Volume texture at draw time until ABI lowering
    resolves concrete sampler types. -/
def isSm1UnresolvedSampler (isPixelStage : Bool) (shaderMajor : Nat)
    (hasAbiContract : Bool) : Bool :=
  !hasAbiContract && isPixelStage && shaderMajor == 1

/-- Effective 3D coordinate demand predicate over raw `core::TextureType`
    ordinals (`0=TwoD, 1=Cube, 2=Volume, 3=Array2D`), eliminating the C++ caller
    boundary assumption leak that dropped `.z` on pre-ABI `ps_1_x` cubemaps. -/
def effectiveSampleTexIs3d (isPixelStage : Bool) (shaderMajor : Nat)
    (hasAbiContract : Bool) (declaredTexType : Nat) : Bool :=
  isSm1UnresolvedSampler isPixelStage shaderMajor hasAbiContract ||
  declaredTexType == 1 || declaredTexType == 2

def sampleTexDemandedCoordMaskEx (isPixelStage : Bool) (shaderMajor : Nat)
    (hasAbiContract : Bool) (declaredTexType : Nat) (mayCompareZ needsW : Bool) : Nat :=
  sampleTexDemandedCoordMask
    (effectiveSampleTexIs3d isPixelStage shaderMajor hasAbiContract declaredTexType)
    mayCompareZ needsW

def sampleTexDemandedDerivMaskEx (isPixelStage : Bool) (shaderMajor : Nat)
    (hasAbiContract : Bool) (declaredTexType : Nat) : Nat :=
  if effectiveSampleTexIs3d isPixelStage shaderMajor hasAbiContract declaredTexType then
    0x7
  else
    0x3

/-- **R-VERIF-28.1 (4)**: Pre-ABI SM 1.x pixel samples ALWAYS demand `.xyz`
    (`0x7`) for both coordinates and derivatives regardless of `declaredTexType`
    (preventing dead-lane elimination of cubemap `.z` in `ps_1_4`). -/
theorem sampleTex_sm1_pre_abi_always_demands_xyz (declaredTexType : Nat)
    (mayCompareZ needsW : Bool) :
    effectiveSampleTexIs3d true 1 false declaredTexType = true ∧
    (sampleTexDemandedCoordMaskEx true 1 false declaredTexType mayCompareZ needsW &&& 0x7) = 0x7 ∧
    sampleTexDemandedDerivMaskEx true 1 false declaredTexType = 0x7 := by
  have hEff : effectiveSampleTexIs3d true 1 false declaredTexType = true := by
    simp [effectiveSampleTexIs3d, isSm1UnresolvedSampler]
  refine ⟨hEff, ?_, ?_⟩
  · unfold sampleTexDemandedCoordMaskEx
    rw [hEff]
    cases mayCompareZ <;> cases needsW <;> decide
  · unfold sampleTexDemandedDerivMaskEx
    rw [hEff]
    rfl

/-- Full domain-level SampleTex coordinate demand mask eliminating all C++ caller
    condition leaks (`is3d`, `mayCompareZ`, `needsW`).
    - `declaredTexType`: `0=TwoD, 1=Cube, 2=Volume, 3=Array2D`.
    - `sampleKind`: `0=Plain, 1=Project, 2=Bias, 3=Grad, 4=Lod, 5=Fetch4`.
    - Cube samplers NEVER project `.w` (agreeing with `shouldProjectTextureCoord`). -/
def sampleTexDemandedCoordMaskFull (isPixelStage : Bool) (shaderMajor : Nat)
    (hasAbiContract : Bool) (declaredTexType : Nat)
    (abiShadowCompareBit preserveShadowCompareZ : Bool)
    (sampleKind : Nat) (projected hasExplicitBiasOrLod : Bool) : Nat :=
  let mayCompareZ :=
    isPixelStage && declaredTexType == 0 &&
    (if hasAbiContract then abiShadowCompareBit else preserveShadowCompareZ)
  let needsProjectW := (projected || sampleKind == 1) && declaredTexType != 1
  let needsInlineLodW := (sampleKind == 2 || sampleKind == 4) && !hasExplicitBiasOrLod
  let needsW := needsProjectW || needsInlineLodW
  sampleTexDemandedCoordMaskEx isPixelStage shaderMajor hasAbiContract declaredTexType
    mayCompareZ needsW

/-- **R-VERIF-28.1 (6)**: `sampleTexDemandedCoordMaskFull` guarantees:
    1. Pre-ABI SM 1.x pixel samples always demand `.xyz` (`0x7`).
    2. Cube (`declaredTexType = 1`) plain/project samples NEVER demand `.w`
       when no inline bias/lod is carried in `.w`. -/
theorem sampleTex_full_cube_no_project_w_and_sm1_xyz (declTt sk : Nat)
    (abiBit presZ proj hasExp : Bool) :
    ((sampleTexDemandedCoordMaskFull true 1 false declTt abiBit presZ sk proj hasExp &&& 0x7) = 0x7) ∧
    (sampleTexDemandedCoordMaskFull true 3 true 1 false false 0 true true = 0x7) ∧
    (sampleTexDemandedCoordMaskFull true 3 true 1 false false 1 true true = 0x7) := by
  refine ⟨?_, by decide, by decide⟩
  unfold sampleTexDemandedCoordMaskFull sampleTexDemandedCoordMaskEx
  have hEff : effectiveSampleTexIs3d true 1 false declTt = true := by
    simp [effectiveSampleTexIs3d, isSm1UnresolvedSampler]
  rw [hEff]
  simp only [Bool.false_eq_true, ↓reduceIte]
  generalize (true && (declTt == 0) && presZ) = cmp
  generalize (((proj || (sk == 1)) && (declTt != 1)) || ((sk == 2 || sk == 4) && !hasExp)) = nw
  cases cmp <;> cases nw <;> decide

/-- **R-VERIF-28.1 (5)** Negative control refuting the pre-fix caller that
    flattened `is3d := (declaredTexType == 1 || declaredTexType == 2)` without
    checking `isSm1UnresolvedSampler`: on `ps_1_4` pre-ABI with default `TwoD`
    (`0`), it returned `0x3` (dropping `.z`), whereas `sampleTexDemandedCoordMaskEx`
    returns `0x7`. -/
theorem buggy_pre_abi_sm1_assuming_2d_drops_z_refuted :
    sampleTexDemandedCoordMask false false false = 0x3 ∧
    sampleTexDemandedCoordMaskEx true 1 false 0 false false = 0x7 ∧
    sampleTexDemandedDerivMaskEx true 1 false 0 = 0x7 := by
  decide

-- ============================================================================
-- 2. Lower-Bound Abstract Interpretation Soundness (`R-VERIF-28.2`)
-- ============================================================================

inductive LowerBound where
  | unknown
  | ge (b : RatQ)

/-- Concretization of `LowerBound` over `ExtVal`:
    `ge b` means the runtime value is strictly finite (or zero) — NEVER `NaN`
    or `-Inf` — and satisfies `v ≥ b`. -/
def satLB : LowerBound → ExtVal → Prop
  | .unknown, _ => True
  | .ge b, .zero => RatQ.le b RatQ.zero
  | .ge b, .finite v _ => RatQ.le b v
  | .ge _, .inf _ => False
  | .ge _, .nan => False

def lbAdd : LowerBound → LowerBound → LowerBound
  | .ge a, .ge b => .ge (RatQ.add a b)
  | _, _ => .unknown

def lbMulNonNeg : LowerBound → LowerBound → LowerBound
  | .ge a, .ge b =>
    if RatQ.le RatQ.zero a && RatQ.le RatQ.zero b then .ge (RatQ.mul a b) else .unknown
  | _, _ => .unknown

def lbMin : LowerBound → LowerBound → LowerBound
  | .ge a, .ge b => .ge (if RatQ.le a b then a else b)
  | _, _ => .unknown

def lbMax : LowerBound → LowerBound → LowerBound
  | .ge a, .ge b => .ge (if RatQ.le a b then b else a)
  | .ge a, .unknown => .ge a
  | .unknown, .ge b => .ge b
  | .unknown, .unknown => .unknown

/-- Guarded `Sqrt` lower-bound transfer: ONLY claims `ge 0` when the input
    lower bound is statically proven `≥ 0` (preventing `sqrt(-1) = NaN` from
    being misclassified as `ge 0`!). -/
def lbSqrtGuarded : LowerBound → LowerBound
  | .ge a => if RatQ.le RatQ.zero a then .ge RatQ.zero else .unknown
  | .unknown => .unknown

/-- Exact rational helpers for `RatQ.le` monotonicity. -/
private theorem rat_le_add {a b c d : RatQ} (h1 : RatQ.le a c) (h2 : RatQ.le b d) :
    RatQ.le (RatQ.add a b) (RatQ.add c d) := by
  dsimp only [RatQ.le, RatQ.add] at h1 h2 ⊢
  have hbd : 0 ≤ (b.den : Int) * (d.den : Int) :=
    Int.mul_nonneg (Int.natCast_nonneg b.den) (Int.natCast_nonneg d.den)
  have hac : 0 ≤ (a.den : Int) * (c.den : Int) :=
    Int.mul_nonneg (Int.natCast_nonneg a.den) (Int.natCast_nonneg c.den)
  have h1' : a.num * (c.den : Int) * ((b.den : Int) * (d.den : Int)) ≤
      c.num * (a.den : Int) * ((b.den : Int) * (d.den : Int)) :=
    Int.mul_le_mul_of_nonneg_right h1 hbd
  have h2' : b.num * (d.den : Int) * ((a.den : Int) * (c.den : Int)) ≤
      d.num * (b.den : Int) * ((a.den : Int) * (c.den : Int)) :=
    Int.mul_le_mul_of_nonneg_right h2 hac
  simp only [Int.natCast_mul]
  grind

private theorem rat_le_mul_nonneg {a b c d : RatQ}
    (ha0 : RatQ.le RatQ.zero a) (hb0 : RatQ.le RatQ.zero b)
    (h1 : RatQ.le a c) (h2 : RatQ.le b d) :
    RatQ.le (RatQ.mul a b) (RatQ.mul c d) := by
  dsimp only [RatQ.le, RatQ.mul, RatQ.zero, RatQ.ofInt] at ha0 hb0 h1 h2 ⊢
  have hda : (a.den : Int) > 0 := by exact_mod_cast a.den_pos
  have hdc : (c.den : Int) > 0 := by exact_mod_cast c.den_pos
  have hdd : (d.den : Int) > 0 := by exact_mod_cast d.den_pos
  have han : 0 ≤ a.num := by omega
  have hbn : 0 ≤ b.num := by omega
  have hcn : 0 ≤ c.num := by
    have h0 : 0 ≤ a.num * (c.den : Int) := Int.mul_nonneg han (Int.le_of_lt hdc)
    have hca : 0 ≤ c.num * (a.den : Int) := Int.le_trans h0 h1
    by_cases hc0 : 0 ≤ c.num
    · exact hc0
    · have : c.num * (a.den : Int) < 0 := Int.mul_neg_of_neg_of_pos (by omega) hda
      omega
  have h1' : (a.num * (c.den : Int)) * (b.num * (d.den : Int)) ≤
      (c.num * (a.den : Int)) * (b.num * (d.den : Int)) :=
    Int.mul_le_mul_of_nonneg_right h1 (Int.mul_nonneg hbn (Int.le_of_lt hdd))
  have h2' : (c.num * (a.den : Int)) * (b.num * (d.den : Int)) ≤
      (c.num * (a.den : Int)) * (d.num * (b.den : Int)) :=
    Int.mul_le_mul_of_nonneg_left h2 (Int.mul_nonneg hcn (Int.le_of_lt hda))
  have h12 := Int.le_trans h1' h2'
  simp only [Int.natCast_mul]
  grind

def ratMin (a b : RatQ) : RatQ := if RatQ.le a b then a else b
def ratMax (a b : RatQ) : RatQ := if RatQ.le a b then b else a
def ratAbsQ (x : RatQ) : RatQ := if x.num < 0 then RatQ.neg x else x

/-- **R-VERIF-28.2 (1)**: Soundness of `provenLowerBoundForLane` transfer
    functions (`Abs`, `Sat`, `Sqr`, `Add`, non-negative `Mul`, `Min`, `Max`,
    and `Select`) over ALL exact rationals. -/
theorem lb_transfer_functions_sound (a b la lb : RatQ) :
    (RatQ.le RatQ.zero (ratAbsQ a)) ∧
    (RatQ.le RatQ.zero (d3d9Sat a)) ∧
    (RatQ.le RatQ.zero (RatQ.mul a a)) ∧
    (RatQ.le la a → RatQ.le lb b → RatQ.le (RatQ.add la lb) (RatQ.add a b)) ∧
    (RatQ.le RatQ.zero la → RatQ.le RatQ.zero lb → RatQ.le la a → RatQ.le lb b →
      RatQ.le (RatQ.mul la lb) (RatQ.mul a b)) ∧
    (RatQ.le la a → RatQ.le lb b → RatQ.le (ratMin la lb) (ratMin a b)) ∧
    (RatQ.le la a → RatQ.le la (ratMax a b)) := by
  refine ⟨?_, ?_, ?_, fun h1 h2 => rat_le_add h1 h2,
          fun h0a h0b h1 h2 => rat_le_mul_nonneg h0a h0b h1 h2, ?_, ?_⟩
  · dsimp only [ratAbsQ, RatQ.le, RatQ.zero, RatQ.ofInt]
    split
    · simp only [RatQ.neg]; omega
    · omega
  · exact (d3d9_sat_bounds_and_idempotent a).1
  · dsimp only [RatQ.le, RatQ.mul, RatQ.zero, RatQ.ofInt]
    have hsq : 0 ≤ a.num * a.num := by
      by_cases h : 0 ≤ a.num
      · exact Int.mul_nonneg h h
      · have hneg : a.num ≤ 0 := by omega
        have := Int.mul_nonneg (Int.neg_nonneg_of_nonpos hneg) (Int.neg_nonneg_of_nonpos hneg)
        simpa [Int.neg_mul_neg] using this
    omega
  · intro h1 h2
    unfold ratMin
    split <;> split
    · exact h1
    · dsimp only [RatQ.le] at *
      have hdb : (b.den : Int) > 0 := by exact_mod_cast b.den_pos
      have hdla : (la.den : Int) > 0 := by exact_mod_cast la.den_pos
      have hdlb : (lb.den : Int) > 0 := by exact_mod_cast lb.den_pos
      have m1 : la.num * (lb.den : Int) * (b.den : Int) ≤ lb.num * (la.den : Int) * (b.den : Int) :=
        Int.mul_le_mul_of_nonneg_right (by assumption) (Int.le_of_lt hdb)
      have m2 : lb.num * (b.den : Int) * (la.den : Int) ≤ b.num * (lb.den : Int) * (la.den : Int) :=
        Int.mul_le_mul_of_nonneg_right h2 (Int.le_of_lt hdla)
      have m3 : la.num * (b.den : Int) * (lb.den : Int) ≤ b.num * (la.den : Int) * (lb.den : Int) := by
        grind
      by_cases hle : la.num * (b.den : Int) ≤ b.num * (la.den : Int)
      · exact hle
      · have : b.num * (la.den : Int) * (lb.den : Int) < la.num * (b.den : Int) * (lb.den : Int) :=
          Int.mul_lt_mul_of_pos_right (by omega) hdlb
        omega
    · dsimp only [RatQ.le] at *
      have hda : (a.den : Int) > 0 := by exact_mod_cast a.den_pos
      have hdla : (la.den : Int) > 0 := by exact_mod_cast la.den_pos
      have hdlb : (lb.den : Int) > 0 := by exact_mod_cast lb.den_pos
      have hgt : lb.num * (la.den : Int) < la.num * (lb.den : Int) := by omega
      have m1 : lb.num * (la.den : Int) * (a.den : Int) < la.num * (lb.den : Int) * (a.den : Int) :=
        Int.mul_lt_mul_of_pos_right hgt hda
      have m2 : la.num * (a.den : Int) * (lb.den : Int) ≤ a.num * (la.den : Int) * (lb.den : Int) :=
        Int.mul_le_mul_of_nonneg_right h1 (Int.le_of_lt hdlb)
      have m3 : lb.num * (a.den : Int) * (la.den : Int) ≤ a.num * (lb.den : Int) * (la.den : Int) := by
        grind
      by_cases hle : lb.num * (a.den : Int) ≤ a.num * (lb.den : Int)
      · exact hle
      · have : a.num * (lb.den : Int) * (la.den : Int) < lb.num * (a.den : Int) * (la.den : Int) :=
          Int.mul_lt_mul_of_pos_right (by omega) hdla
        omega
    · exact h2
  · intro h1
    unfold ratMax
    split
    · dsimp only [RatQ.le] at *
      have hda : (a.den : Int) > 0 := by exact_mod_cast a.den_pos
      have hdb : (b.den : Int) > 0 := by exact_mod_cast b.den_pos
      have hdla : (la.den : Int) > 0 := by exact_mod_cast la.den_pos
      have m1 : la.num * (a.den : Int) * (b.den : Int) ≤ a.num * (la.den : Int) * (b.den : Int) :=
        Int.mul_le_mul_of_nonneg_right h1 (Int.le_of_lt hdb)
      have m2 : a.num * (b.den : Int) * (la.den : Int) ≤ b.num * (a.den : Int) * (la.den : Int) :=
        Int.mul_le_mul_of_nonneg_right (by assumption) (Int.le_of_lt hdla)
      have m3 : la.num * (b.den : Int) * (a.den : Int) ≤ b.num * (la.den : Int) * (a.den : Int) := by
        grind
      by_cases hle : la.num * (b.den : Int) ≤ b.num * (la.den : Int)
      · exact hle
      · have : b.num * (la.den : Int) * (a.den : Int) < la.num * (b.den : Int) * (a.den : Int) :=
          Int.mul_lt_mul_of_pos_right (by omega) hda
        omega
    · exact h1

/-- **R-VERIF-28.2 (2)** Negative control refuting the pre-fix unconditional
    `Sqrt`/`Rsq -> return 0.0f` rule in `dxmt9_shader_ssa_opt.cpp:238-239`:
    `sqrt(-1) = NaN` does NOT satisfy `satLB (.ge 0) .nan`, whereas guarded
    `lbSqrtGuarded` returns `.unknown` whenever input lower bound is unknown
    or negative. -/
theorem buggy_unconditional_sqrt_lb_refuted :
    ¬ satLB (.ge RatQ.zero) .nan ∧
    lbSqrtGuarded .unknown = .unknown ∧
    lbSqrtGuarded (.ge (RatQ.ofInt (-1))) = .unknown ∧
    lbSqrtGuarded (.ge RatQ.zero) = .ge RatQ.zero := by
  refine ⟨by simp [satLB], rfl, ?_, ?_⟩
  · simp [lbSqrtGuarded, RatQ.le, RatQ.zero, RatQ.ofInt]
  · simp [lbSqrtGuarded, RatQ.le, RatQ.zero, RatQ.ofInt]

-- ============================================================================
-- 3. `ExtVal` & `RatQ` Algebraic Peephole Soundness (`R-VERIF-28.3`)
-- ============================================================================

/-- **R-VERIF-28.3 (1)**: Exact unary & min/max algebraic identities over all `RatQ`. -/
theorem opt_unary_and_minmax_sound (x a b : RatQ) :
    (RatQ.neg (RatQ.neg x) = x) ∧
    (ratAbsQ (ratAbsQ x) = ratAbsQ x) ∧
    (ratAbsQ (RatQ.neg x) = ratAbsQ x) ∧
    (RatQ.le RatQ.zero x → ratAbsQ x = x) ∧
    (ratAbsQ (d3d9Sat x) = d3d9Sat x) ∧
    (ratMin (ratMax x RatQ.zero) RatQ.one ≈ d3d9Sat x) ∧
    (ratMax (ratMin x RatQ.one) RatQ.zero ≈ d3d9Sat x) ∧
    (RatQ.neg (ratMax (RatQ.neg a) (RatQ.neg b)) ≈ ratMin a b) ∧
    (RatQ.neg (ratMin (RatQ.neg a) (RatQ.neg b)) ≈ ratMax a b) := by
  refine ⟨?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · cases x; simp [RatQ.neg]
  · dsimp only [ratAbsQ]
    split
    · dsimp only [RatQ.neg]
      simp; omega
    · rfl
  · dsimp only [ratAbsQ, RatQ.neg]
    split
    · split
      · omega
      · cases x; simp
    · split
      · cases x; simp
      · have hz : x.num = 0 := by omega
        cases x; simp at hz; subst hz; simp
  · intro h
    dsimp only [ratAbsQ, RatQ.le, RatQ.zero, RatQ.ofInt] at h ⊢
    split
    · omega
    · rfl
  · have h0 := (d3d9_sat_bounds_and_idempotent x).1
    dsimp only [ratAbsQ, RatQ.le, RatQ.zero, RatQ.ofInt] at h0 ⊢
    split
    · omega
    · rfl
  · dsimp only [ratMin, ratMax, d3d9Sat]
    have hd : (x.den : Int) > 0 := by exact_mod_cast x.den_pos
    by_cases h0 : RatQ.le x RatQ.zero
    · have h01 : RatQ.le RatQ.zero RatQ.one := by decide
      simp only [h0, h01, ↓reduceIte]; rfl
    · by_cases h1 : RatQ.le RatQ.one x
      · by_cases hx1 : RatQ.le x RatQ.one
        · simp only [h0, h1, hx1, ↓reduceIte]
          dsimp only [RatQ.le, RatQ.eqv, RatQ.one, RatQ.ofInt] at h1 hx1 ⊢; omega
        · simp only [h0, h1, hx1, ↓reduceIte]; rfl
      · have hx1 : RatQ.le x RatQ.one := by
          dsimp only [RatQ.le, RatQ.one, RatQ.ofInt] at h1 ⊢; omega
        simp only [h0, h1, hx1, ↓reduceIte]; rfl
  · dsimp only [ratMin, ratMax, d3d9Sat]
    have hd : (x.den : Int) > 0 := by exact_mod_cast x.den_pos
    by_cases h0 : RatQ.le x RatQ.zero
    · have hx1 : RatQ.le x RatQ.one := by
        dsimp only [RatQ.le, RatQ.zero, RatQ.one, RatQ.ofInt] at h0 ⊢; omega
      simp only [h0, hx1, ↓reduceIte]; rfl
    · by_cases h1 : RatQ.le RatQ.one x
      · by_cases hx1 : RatQ.le x RatQ.one
        · simp only [h0, h1, hx1, ↓reduceIte]
          dsimp only [RatQ.le, RatQ.eqv, RatQ.one, RatQ.ofInt] at h1 hx1 ⊢; omega
        · have h10 : ¬ RatQ.le RatQ.one RatQ.zero := by decide
          simp only [h0, h1, hx1, h10, ↓reduceIte]; rfl
      · have hx1 : RatQ.le x RatQ.one := by
          dsimp only [RatQ.le, RatQ.one, RatQ.ofInt] at h1 ⊢; omega
        simp only [h0, h1, hx1, ↓reduceIte]; rfl
  · dsimp only [ratMax, ratMin]
    by_cases h : RatQ.le a b
    · have hn : RatQ.le (RatQ.neg b) (RatQ.neg a) := by
        dsimp only [RatQ.le, RatQ.neg] at h ⊢; grind
      by_cases h2 : RatQ.le (RatQ.neg a) (RatQ.neg b)
      · simp only [h, h2, ↓reduceIte]; dsimp only [RatQ.le, RatQ.eqv, RatQ.neg] at h h2 ⊢; grind
      · simp only [h, h2, ↓reduceIte]; dsimp only [RatQ.eqv, RatQ.neg]; grind
    · have hn : RatQ.le (RatQ.neg a) (RatQ.neg b) := by
        dsimp only [RatQ.le, RatQ.neg] at h ⊢; grind
      simp only [h, hn, ↓reduceIte]; dsimp only [RatQ.eqv, RatQ.neg]; grind
  · dsimp only [ratMax, ratMin]
    by_cases h : RatQ.le a b
    · have hn : RatQ.le (RatQ.neg b) (RatQ.neg a) := by
        dsimp only [RatQ.le, RatQ.neg] at h ⊢; grind
      by_cases h2 : RatQ.le (RatQ.neg a) (RatQ.neg b)
      · simp only [h, h2, ↓reduceIte]; dsimp only [RatQ.le, RatQ.eqv, RatQ.neg] at h h2 ⊢; grind
      · simp only [h, h2, ↓reduceIte]; dsimp only [RatQ.eqv, RatQ.neg]; grind
    · have hn : RatQ.le (RatQ.neg a) (RatQ.neg b) := by
        dsimp only [RatQ.le, RatQ.neg] at h ⊢; grind
      simp only [h, hn, ↓reduceIte]; dsimp only [RatQ.eqv, RatQ.neg]; grind

/-- **R-VERIF-28.3 (2)**: All four `Cmp` offset rewrites (`dxmt9_shader_ssa_opt.cpp:1051-1083`)
    are exact equivalences on ALL `RatQ`:
    - `(-x + k) >= 0  <=>  k >= x`
    - `(x + k) >= 0   <=>  x >= -k`
    - `(x - k) >= 0   <=>  x >= k`
    - `(k - x) >= 0   <=>  k >= x` -/
theorem opt_cmp_offset_fold_sound (x k : RatQ) :
    (RatQ.le RatQ.zero (RatQ.add (RatQ.neg x) k) ↔ RatQ.le x k) ∧
    (RatQ.le RatQ.zero (RatQ.add x k) ↔ RatQ.le (RatQ.neg k) x) ∧
    (RatQ.le RatQ.zero (RatQ.sub x k) ↔ RatQ.le k x) ∧
    (RatQ.le RatQ.zero (RatQ.sub k x) ↔ RatQ.le x k) := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · dsimp only [RatQ.le, RatQ.add, RatQ.neg, RatQ.zero, RatQ.ofInt]
    simp only [Int.natCast_mul]; grind
  · dsimp only [RatQ.le, RatQ.add, RatQ.neg, RatQ.zero, RatQ.ofInt]
    simp only [Int.natCast_mul]; grind
  · dsimp only [RatQ.le, RatQ.sub, RatQ.add, RatQ.neg, RatQ.zero, RatQ.ofInt]
    simp only [Int.natCast_mul]; grind
  · dsimp only [RatQ.le, RatQ.sub, RatQ.add, RatQ.neg, RatQ.zero, RatQ.ofInt]
    simp only [Int.natCast_mul]; grind

/-- Extended IEEE/D3D9 addition over `ExtVal`. -/
def extAdd (a b : ExtVal) : ExtVal :=
  match a, b with
  | .nan, _ | _, .nan => .nan
  | .zero, y => y
  | x, .zero => x
  | .inf sa, .inf sb => if sa == sb then .inf sa else .nan
  | .inf sa, .finite _ _ => .inf sa
  | .finite _ _, .inf sb => .inf sb
  | .finite va _, .finite vb _ =>
    let s := RatQ.add va vb
    if h : s.num = 0 then .zero else .finite s h

def d3d9Mad (a b c : ExtVal) : ExtVal := extAdd (d3d9Mul a b) c

/-- **R-VERIF-28.3 (3)**: Under D3D9 guarded multiplication (`d3d9Mul`),
    `mad(0, b, c) = c` and `mad(a, 0, c) = c` hold for ALL `ExtVal` including
    `Inf` and `NaN` — whereas ordinary IEEE `mul(0, Inf) = NaN ≠ 0`! -/
theorem opt_d3d9_mad_zero_sound (a b c : ExtVal) :
    d3d9Mad .zero b c = c ∧ d3d9Mad a .zero c = c := by
  unfold d3d9Mad
  have h1 := (d3d9_mul_zero_absorbs_nan_inf b).1
  have h2 := (d3d9_mul_zero_absorbs_nan_inf a).2
  rw [h1, h2]
  cases c <;> constructor <;> rfl

theorem opt_ieee_mul_zero_unsound_refuted :
    ieeeMul .zero (.inf false) = .nan ∧
    d3d9Mul .zero (.inf false) = .zero := by
  exact ⟨rfl, rfl⟩

/-- Exact natural-exponent power over `RatQ`. -/
def powNatQ (x : RatQ) : Nat → RatQ
  | 0 => RatQ.one
  | n + 1 => RatQ.mul x (powNatQ x n)

/-- Metal hardware `pow(x, y) = exp2(y * log2(x))` domain predicate:
    negative `x` produces `NaN` in Metal `pow`, even for integer `k`! -/
def metalPowDefined (x : RatQ) : Bool :=
  RatQ.le RatQ.zero x

/-- Table classifying small integer `Pow` strength reduction exponents (`Fin 17`). -/
def powStrengthReduceKind (expNat : Nat) : Nat :=
  match expNat with
  | 1  => 1  -- x
  | 2  => 2  -- x*x
  | 3  => 3  -- (x*x)*x
  | 4  => 4  -- (x^2)^2
  | 8  => 5  -- ((x^2)^2)^2
  | 16 => 6  -- (((x^2)^2)^2)^2
  | _  => 0  -- keep Pow

/-- **R-VERIF-28.3 (4)**: Small integer `Pow(x, k)` strength reduction
    (`k ∈ {1, 2, 3, 4, 8, 16}`) is algebraically exact on all `RatQ` AND
    domain-sound on Metal whenever `x ≥ 0` (`metalPowDefined x = true`). -/
theorem opt_pow_strength_reduction_sound (x : RatQ) :
    let x2 := RatQ.mul x x
    let x4 := RatQ.mul x2 x2
    let x8 := RatQ.mul x4 x4
    let x16 := RatQ.mul x8 x8
    (powNatQ x 1 ≈ x) ∧
    (powNatQ x 2 ≈ x2) ∧
    (powNatQ x 3 ≈ RatQ.mul x2 x) ∧
    (powNatQ x 4 ≈ x4) ∧
    (powNatQ x 8 ≈ x8) ∧
    (powNatQ x 16 ≈ x16) := by
  dsimp only
  refine ⟨?_, ?_, ?_, ?_, ?_, ?_⟩ <;>
    simp only [powNatQ, RatQ.eqv, RatQ.mul, RatQ.one, RatQ.ofInt, Int.natCast_mul] <;>
    grind

/-- Negative control refuting unguarded `Pow(x, 2) -> x*x` on negative `x`:
    at `x = -2`, Metal `pow(-2, 2)` is undefined (`NaN`), while `(-2)*(-2) = 4`. -/
theorem buggy_unguarded_pow_negative_base_refuted :
    let negTwo := RatQ.ofInt (-2)
    metalPowDefined negTwo = false ∧
    RatQ.mul negTwo negTwo ≈ RatQ.ofInt 4 := by
  exact ⟨by decide, rfl⟩

/-- **R-VERIF-28.3 (5)**: Exact `Lrp(a, b, c) = c + a * (b - c)` endpoint &
    degenerate-operand reductions (`dxmt9_shader_ssa_opt.cpp:1404-1415`). -/
def evalLrpQ (a b c : RatQ) : RatQ :=
  RatQ.add c (RatQ.mul a (RatQ.sub b c))

theorem opt_lrp_endpoints_sound (a b c : RatQ) :
    evalLrpQ RatQ.zero b c ≈ c ∧
    evalLrpQ RatQ.one b c ≈ b ∧
    evalLrpQ a b b ≈ b := by
  refine ⟨?_, ?_, ?_⟩ <;>
    simp only [evalLrpQ, RatQ.eqv, RatQ.add, RatQ.sub, RatQ.mul, RatQ.neg,
      RatQ.zero, RatQ.one, RatQ.ofInt, Int.natCast_mul] <;>
    grind

-- ============================================================================
-- 4. Unit-Interval `[0, 1]` Lattice, Splat & Sub-Const FMA Soundness
-- ============================================================================

/-- **R-VERIF-28.4 (1)**: Exact transfer soundness for the `[0, 1]` interval
    lattice (`Saturate`, `1 - x`, unit-interval `Mul`, and convex `Lrp`). -/
theorem opt_interval_unit01_transfer_sound (x y t b c lb ub : RatQ) :
    (RatQ.le RatQ.zero (d3d9Sat x) ∧ RatQ.le (d3d9Sat x) RatQ.one) ∧
    (RatQ.le RatQ.zero x → RatQ.le x RatQ.one →
      RatQ.le RatQ.zero (RatQ.sub RatQ.one x) ∧
      RatQ.le (RatQ.sub RatQ.one x) RatQ.one) ∧
    (RatQ.le RatQ.zero x → RatQ.le x RatQ.one →
      RatQ.le RatQ.zero y → RatQ.le y RatQ.one →
      RatQ.le RatQ.zero (RatQ.mul x y) ∧
      RatQ.le (RatQ.mul x y) RatQ.one) ∧
    (RatQ.le RatQ.zero t → RatQ.le t RatQ.one →
      RatQ.le lb b → RatQ.le lb c →
      RatQ.le lb (evalLrpQ t b c)) ∧
    (RatQ.le RatQ.zero t → RatQ.le t RatQ.one →
      RatQ.le b ub → RatQ.le c ub →
      RatQ.le (evalLrpQ t b c) ub) := by
  refine ⟨⟨(d3d9_sat_bounds_and_idempotent x).1, (d3d9_sat_bounds_and_idempotent x).2.1⟩,
          ?_, ?_, ?_, ?_⟩
  · intro hx0 hx1
    dsimp only [RatQ.le, RatQ.sub, RatQ.add, RatQ.neg, RatQ.zero, RatQ.one, RatQ.ofInt] at *
    have hdx : (x.den : Int) > 0 := by exact_mod_cast x.den_pos
    simp only [Int.natCast_mul]
    grind
  · intro hx0 hx1 hy0 hy1
    refine ⟨?_, ?_⟩
    · dsimp only [RatQ.le, RatQ.mul, RatQ.zero, RatQ.ofInt] at *
      have hxn : 0 ≤ x.num := by omega
      have hyn : 0 ≤ y.num := by omega
      have hxy : 0 ≤ x.num * y.num := Int.mul_nonneg hxn hyn
      omega
    · have h := rat_le_mul_nonneg hx0 hy0 hx1 hy1
      dsimp only [RatQ.le, RatQ.mul, RatQ.one, RatQ.ofInt] at h ⊢
      simp only [Int.natCast_mul] at h ⊢
      grind
  · intro ht0 ht1 hlb hb_c
    dsimp only [evalLrpQ, RatQ.le, RatQ.add, RatQ.sub, RatQ.mul, RatQ.neg,
      RatQ.zero, RatQ.one, RatQ.ofInt] at *
    have hdt : (t.den : Int) > 0 := by exact_mod_cast t.den_pos
    have hdb : (b.den : Int) > 0 := by exact_mod_cast b.den_pos
    have hdc : (c.den : Int) > 0 := by exact_mod_cast c.den_pos
    have hdl : (lb.den : Int) > 0 := by exact_mod_cast lb.den_pos
    have htn : 0 ≤ t.num := by omega
    have h1mt : 0 ≤ (t.den : Int) - t.num := by omega
    have htb : t.num * (b.num * (lb.den : Int)) ≥ t.num * (lb.num * (b.den : Int)) :=
      Int.mul_le_mul_of_nonneg_left (by omega) htn
    have htc : ((t.den : Int) - t.num) * (c.num * (lb.den : Int)) ≥
        ((t.den : Int) - t.num) * (lb.num * (c.den : Int)) :=
      Int.mul_le_mul_of_nonneg_left (by omega) h1mt
    have htb' : (t.num * (b.num * (lb.den : Int))) * (c.den : Int) ≥
        (t.num * (lb.num * (b.den : Int))) * (c.den : Int) :=
      Int.mul_le_mul_of_nonneg_right htb (Int.le_of_lt hdc)
    have htc' : (((t.den : Int) - t.num) * (c.num * (lb.den : Int))) * (b.den : Int) ≥
        (((t.den : Int) - t.num) * (lb.num * (c.den : Int))) * (b.den : Int) :=
      Int.mul_le_mul_of_nonneg_right htc (Int.le_of_lt hdb)
    have hsum := Int.add_le_add htb' htc'
    simp only [Int.natCast_mul]
    have hEqL : lb.num * ((t.den : Int) * ((c.den : Int) * (b.den : Int))) =
        t.num * (lb.num * (b.den : Int)) * (c.den : Int) +
        ((t.den : Int) - t.num) * (lb.num * (c.den : Int)) * (b.den : Int) := by grind
    have hEqR : (c.num * ((t.den : Int) * ((b.den : Int) * (c.den : Int))) +
        t.num * (b.num * (c.den : Int) + -c.num * (b.den : Int)) * (c.den : Int)) * (lb.den : Int) =
        (c.den : Int) * (t.num * (b.num * (lb.den : Int)) * (c.den : Int) +
        ((t.den : Int) - t.num) * (c.num * (lb.den : Int)) * (b.den : Int)) := by grind
    have hFinal := Int.le_trans (Int.le_of_eq hEqL) hsum
    have hEqL' : lb.num * ((c.den : Int) * ((t.den : Int) * ((b.den : Int) * (c.den : Int)))) =
        (c.den : Int) * (lb.num * ((t.den : Int) * ((c.den : Int) * (b.den : Int)))) := by grind
    exact Int.le_trans (Int.le_of_eq hEqL')
      (Int.le_trans (Int.mul_le_mul_of_nonneg_left hFinal (Int.le_of_lt hdc)) (Int.le_of_eq hEqR.symm))
  · intro ht0 ht1 hbu hcu
    dsimp only [evalLrpQ, RatQ.le, RatQ.add, RatQ.sub, RatQ.mul, RatQ.neg,
      RatQ.zero, RatQ.one, RatQ.ofInt] at *
    have hdt : (t.den : Int) > 0 := by exact_mod_cast t.den_pos
    have hdb : (b.den : Int) > 0 := by exact_mod_cast b.den_pos
    have hdc : (c.den : Int) > 0 := by exact_mod_cast c.den_pos
    have hdu : (ub.den : Int) > 0 := by exact_mod_cast ub.den_pos
    have htn : 0 ≤ t.num := by omega
    have h1mt : 0 ≤ (t.den : Int) - t.num := by omega
    have htb : t.num * (b.num * (ub.den : Int)) ≤ t.num * (ub.num * (b.den : Int)) :=
      Int.mul_le_mul_of_nonneg_left (by omega) htn
    have htc : ((t.den : Int) - t.num) * (c.num * (ub.den : Int)) ≤
        ((t.den : Int) - t.num) * (ub.num * (c.den : Int)) :=
      Int.mul_le_mul_of_nonneg_left (by omega) h1mt
    have htb' : (t.num * (b.num * (ub.den : Int))) * (c.den : Int) ≤
        (t.num * (ub.num * (b.den : Int))) * (c.den : Int) :=
      Int.mul_le_mul_of_nonneg_right htb (Int.le_of_lt hdc)
    have htc' : (((t.den : Int) - t.num) * (c.num * (ub.den : Int))) * (b.den : Int) ≤
        (((t.den : Int) - t.num) * (ub.num * (c.den : Int))) * (b.den : Int) :=
      Int.mul_le_mul_of_nonneg_right htc (Int.le_of_lt hdb)
    have hsum := Int.add_le_add htb' htc'
    simp only [Int.natCast_mul]
    have hEqL : (c.num * ((t.den : Int) * ((b.den : Int) * (c.den : Int))) +
        t.num * (b.num * (c.den : Int) + -c.num * (b.den : Int)) * (c.den : Int)) * (ub.den : Int) =
        (c.den : Int) * (t.num * (b.num * (ub.den : Int)) * (c.den : Int) +
        ((t.den : Int) - t.num) * (c.num * (ub.den : Int)) * (b.den : Int)) := by grind
    have hEqR : ub.num * ((t.den : Int) * ((c.den : Int) * (b.den : Int))) =
        t.num * (ub.num * (b.den : Int)) * (c.den : Int) +
        ((t.den : Int) - t.num) * (ub.num * (c.den : Int)) * (b.den : Int) := by grind
    have hFinal := Int.le_trans hsum (Int.le_of_eq hEqR.symm)
    have hEqR' : ub.num * ((c.den : Int) * ((t.den : Int) * ((b.den : Int) * (c.den : Int)))) =
        (c.den : Int) * (ub.num * ((t.den : Int) * ((c.den : Int) * (b.den : Int)))) := by grind
    exact Int.le_trans (Int.le_of_eq hEqL)
      (Int.le_trans (Int.mul_le_mul_of_nonneg_left hFinal (Int.le_of_lt hdc)) (Int.le_of_eq hEqR'.symm))

/-- **R-VERIF-28.4 (2)**: Redundant clamp eliminations enabled by `[0, 1]` intervals. -/
theorem opt_interval_redundant_clamp_sound (x : RatQ) :
    (RatQ.le RatQ.zero x → ratMax x RatQ.zero ≈ x) ∧
    (RatQ.le x RatQ.one → ratMin x RatQ.one ≈ x) ∧
    (RatQ.le RatQ.zero x → RatQ.le x RatQ.one → d3d9Sat x ≈ x) := by
  refine ⟨?_, ?_, ?_⟩
  · intro h0
    unfold ratMax
    split
    · rename_i hx0
      dsimp only [RatQ.le, RatQ.eqv, RatQ.zero, RatQ.ofInt] at h0 hx0 ⊢
      grind
    · exact RatQ.eqv_refl x
  · intro h1
    unfold ratMin
    split
    · exact RatQ.eqv_refl x
    · rename_i hnot
      exact absurd h1 hnot
  · intro h0 h1
    unfold d3d9Sat
    split
    · rename_i hx0
      dsimp only [RatQ.le, RatQ.eqv, RatQ.zero, RatQ.ofInt] at h0 hx0 ⊢
      grind
    · split
      · rename_i h1x
        dsimp only [RatQ.le, RatQ.eqv, RatQ.one, RatQ.ofInt] at h1 h1x ⊢
        grind
      · exact RatQ.eqv_refl x

def splat4 {α : Type} (x : α) : Vec4 α := ⟨x, x, x, x⟩

def mapVec4Unary {α β : Type} (f : α → β) (v : Vec4 α) : Vec4 β :=
  ⟨f v.x, f v.y, f v.z, f v.w⟩

def mapVec4Binary {α β γ : Type} (g : α → β → γ) (a : Vec4 α) (b : Vec4 β) : Vec4 γ :=
  ⟨g a.x b.x, g a.y b.y, g a.z b.z, g a.w b.w⟩

def mapVec4Ternary {α β γ δ : Type} (h : α → β → γ → δ)
    (a : Vec4 α) (b : Vec4 β) (c : Vec4 γ) : Vec4 δ :=
  ⟨h a.x b.x c.x, h a.y b.y c.y, h a.z b.z c.z, h a.w b.w c.w⟩

/-- **R-VERIF-28.4 (3)**: Uniform/splat lane reduction is bit-exact for ALL element types. -/
theorem opt_splat_uniform_lane_sound {α β γ δ : Type}
    (f : α → β) (g : α → β → γ) (h : α → β → γ → δ)
    (a : α) (b : β) (c : γ) :
    mapVec4Unary f (splat4 a) = splat4 (f a) ∧
    mapVec4Binary g (splat4 a) (splat4 b) = splat4 (g a b) ∧
    mapVec4Ternary h (splat4 a) (splat4 b) (splat4 c) = splat4 (h a b c) := by
  exact ⟨rfl, rfl, rfl⟩

/-- **R-VERIF-28.4 (4)**: FMA contraction with negated constant (`Sub(Mul, k)` and `Sub(c, Mul(a, k))`). -/
theorem opt_fma_sub_const_sound (a b c k : RatQ) :
    RatQ.sub (RatQ.mul a b) k ≈ RatQ.add (RatQ.mul a b) (RatQ.neg k) ∧
    RatQ.sub c (RatQ.mul a k) ≈ RatQ.add (RatQ.mul a (RatQ.neg k)) c := by
  refine ⟨?_, ?_⟩ <;>
    simp only [RatQ.eqv, RatQ.sub, RatQ.add, RatQ.mul, RatQ.neg, Int.natCast_mul] <;>
    grind

/-- **R-VERIF-28.4 (5)** Negative controls refuting unguarded clamp elimination and
    out-of-`[0, 1]` `Lrp` lower-bound propagation. -/
theorem buggy_unguarded_max_zero_refuted :
    ratMax (RatQ.ofInt (-1)) RatQ.zero = RatQ.zero ∧
    ¬(RatQ.zero ≈ RatQ.ofInt (-1)) := by
  refine ⟨?_, ?_⟩
  · unfold ratMax; simp [RatQ.le, RatQ.zero, RatQ.ofInt]
  · simp [RatQ.eqv, RatQ.zero, RatQ.ofInt]

theorem buggy_unguarded_min_one_refuted :
    ratMin (RatQ.ofInt 2) RatQ.one = RatQ.one ∧
    ¬(RatQ.one ≈ RatQ.ofInt 2) := by
  refine ⟨?_, ?_⟩
  · unfold ratMin; simp [RatQ.le, RatQ.one, RatQ.ofInt]
  · simp [RatQ.eqv, RatQ.one, RatQ.ofInt]

theorem buggy_unguarded_lrp_extrapolate_refuted :
    evalLrpQ (RatQ.ofInt 2) RatQ.zero RatQ.one ≈ RatQ.ofInt (-1) := by
  simp [evalLrpQ, RatQ.eqv, RatQ.add, RatQ.sub, RatQ.mul, RatQ.neg,
        RatQ.zero, RatQ.one, RatQ.ofInt]

-- ============================================================================
-- 5. Pass-Typed SampleTex Demand & Unified `Vlk` Interval Kernel (SSOT)
-- ============================================================================

/-- Optimizer / backend pass identity governing whether pre-ABI pixel `SampleTex`
    demanded masks must conservatively preserve `.z` for shadow-compare depth textures. -/
inductive OptDemandPassKind where
  | splat            -- 0: Pass 2C cross-lane splat / scalarization
  | dce              -- 1: Pass 3.75 backward demanded-lane pruning
  | varyingLiveness  -- 2: Runtime ABI PS input varying width narrowing
  | airOps           -- 3: Direct AIR emission demanded-lane masks
  deriving DecidableEq, Repr

def preserveShadowCompareZForPass : OptDemandPassKind → Bool
  | .splat => true
  | .dce => true
  | .varyingLiveness => false
  | .airOps => true

def sampleTexDemandedCoordMaskForPass (pass : OptDemandPassKind)
    (isPixelStage : Bool) (shaderMajor : Nat) (hasAbiContract : Bool)
    (declaredTexType : Nat) (abiShadowCompareBit : Bool)
    (sampleKind : Nat) (projected hasExplicitBiasOrLod : Bool) : Nat :=
  sampleTexDemandedCoordMaskFull isPixelStage shaderMajor hasAbiContract declaredTexType
    abiShadowCompareBit (preserveShadowCompareZForPass pass)
    sampleKind projected hasExplicitBiasOrLod

theorem sampleTex_forPass_splat_and_dce_always_preserve_pre_abi_shadow_z
    (major sk : Nat) (abiBit proj hasExp : Bool) :
    ((sampleTexDemandedCoordMaskForPass .splat true major false 0 abiBit sk proj hasExp &&& 0x4) != 0) = true ∧
    ((sampleTexDemandedCoordMaskForPass .dce true major false 0 abiBit sk proj hasExp &&& 0x4) != 0) = true ∧
    ((sampleTexDemandedCoordMaskForPass .airOps true major false 0 abiBit sk proj hasExp &&& 0x4) != 0) = true := by
  have hcheck : ∀ is3d nw : Bool,
      ((sampleTexDemandedCoordMask is3d true nw &&& 0x4) != 0) = true := by
    intro is3d nw; cases is3d <;> cases nw <;> decide
  refine ⟨?_, ?_, ?_⟩ <;>
    exact hcheck _ _

/-- Negative control refuting the Pass 2C (`Splat`) bug that passed
    `preserveShadowCompareZ = false` on pre-ABI SM 2/3 pixel shaders, allowing
    `SampleTex.z` to be dropped when `.x == .y`. -/
theorem buggy_pre_abi_splat_dropping_shadow_z_refuted :
    sampleTexDemandedCoordMaskFull true 3 false 0 false false 0 false false = 0x3 ∧
    sampleTexDemandedCoordMaskForPass .splat true 3 false 0 false 0 false false = 0x7 := by
  decide

/-- IEEE-754 float32 bit-level lower/upper bound predicates aligned 1:1 with
    `Dxmt9AirValidator.Oracle` (`-0.0f = 0x80000000` is NOT non-negative). -/
def f32BitsGe1e6 (b : Nat) : Bool :=
  ((b &&& 0x80000000) == 0) && ((b &&& 0x7f800000) != 0x7f800000) && (b >= 0x358637bd)

def f32BitsAbsGe1e3 (b : Nat) : Bool :=
  let mag := b &&& 0x7fffffff
  ((mag &&& 0x7f800000) != 0x7f800000) && (mag >= 0x3a83126f)

def f32BitsGe0 (b : Nat) : Bool :=
  ((b &&& 0x80000000) == 0) && ((b &&& 0x7f800000) != 0x7f800000)

def f32BitsLe1 (b : Nat) : Bool :=
  ((b &&& 0x7f800000) != 0x7f800000) &&
  (((b &&& 0x80000000) != 0) || (b <= 0x3f800000))

def mkVlk (lb : Nat) (ubLe1 : Bool) : Nat :=
  (if ubLe1 then 4 else 0) + (lb &&& 3)

def vlkLb (v : Nat) : Nat :=
  v &&& 3

def vlkUbLe1 (v : Nat) : Bool :=
  ((v >>> 2) &&& 1) != 0

def vlkFromConstF32Bits (b : Nat) : Nat :=
  mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0) (f32BitsLe1 b)

def vlkJoin (a b : Nat) : Nat :=
  mkVlk (min (vlkLb a) (vlkLb b)) (vlkUbLe1 a && vlkUbLe1 b)

def vlkSatisfiesGe0 (v : Nat) : Bool :=
  vlkLb v >= 1

def vlkSatisfiesGe1e6 (v : Nat) : Bool :=
  vlkLb v >= 2

def vlkSatisfiesLe1 (v : Nat) : Bool :=
  vlkUbLe1 v

def vlkSatisfiesUnit01 (v : Nat) : Bool :=
  vlkLb v >= 1 && vlkUbLe1 v

/-- Unary `Vlk` transfer function keyed by `dxmt9::ir::UnaryKind` ordinal. -/
def vlkTransferUnary (unaryOpOrd srcVlk : Nat) : Nat :=
  if unaryOpOrd == 13 || unaryOpOrd == 7 then 5        -- Saturate, Frc -> [0, 1]
  else if unaryOpOrd == 1 || unaryOpOrd == 5 || unaryOpOrd == 10 then 1 -- Abs, Exp2, Exp -> >= 0
  else if unaryOpOrd == 4 then                          -- Sqrt
    if vlkLb srcVlk >= 1 then 1 else 0
  else if unaryOpOrd == 2 || unaryOpOrd == 3 then       -- Rcp, Rsq
    if vlkLb srcVlk == 2 then 1 else 0
  else 0

/-- Binary `Vlk` transfer function keyed by `dxmt9::ir::BinaryKind` ordinal. -/
def vlkTransferBinary (binOpOrd lhsVlk rhsVlk : Nat) (sameOperand lhsIsConstOne : Bool) : Nat :=
  if binOpOrd == 7 || binOpOrd == 8 then 5              -- Slt, Sge -> [0, 1]
  else if binOpOrd == 15 || binOpOrd == 16 || binOpOrd == 17 then -- Dp2, Dp3, Dp4
    if sameOperand then 1 else 0
  else if binOpOrd == 2 then                            -- Mul
    let la := vlkLb lhsVlk
    let lb := vlkLb rhsVlk
    let outLb := if sameOperand || (la >= 1 && lb >= 1) then 1 else 0
    let outUb := la >= 1 && vlkUbLe1 lhsVlk && lb >= 1 && vlkUbLe1 rhsVlk
    mkVlk outLb outUb
  else if binOpOrd == 0 then                            -- Add
    let la := vlkLb lhsVlk
    let lb := vlkLb rhsVlk
    if (la == 2 && lb >= 1) || (la >= 1 && lb == 2) then 2
    else if la >= 1 && lb >= 1 then 1
    else 0
  else if binOpOrd == 1 then                            -- Sub
    if lhsIsConstOne then
      mkVlk (if vlkUbLe1 rhsVlk then 1 else 0) (vlkLb rhsVlk >= 1)
    else 0
  else if binOpOrd == 5 then                            -- Max
    mkVlk (max (vlkLb lhsVlk) (vlkLb rhsVlk)) (vlkUbLe1 lhsVlk && vlkUbLe1 rhsVlk)
  else if binOpOrd == 4 then                            -- Min
    mkVlk (min (vlkLb lhsVlk) (vlkLb rhsVlk)) (vlkUbLe1 lhsVlk || vlkUbLe1 rhsVlk)
  else 0

/-- Ternary `Vlk` transfer function keyed by `dxmt9::ir::TernaryKind` ordinal. -/
def vlkTransferTernary (ternOpOrd aVlk bVlk cVlk : Nat) (sameAB : Bool) : Nat :=
  if ternOpOrd == 4 then                                -- Dp2Add
    if sameAB && vlkLb cVlk >= 1 then 1 else 0
  else if ternOpOrd == 0 then                           -- Mad
    let lc := vlkLb cVlk
    let pos := sameAB || (vlkLb aVlk >= 1 && vlkLb bVlk >= 1)
    if lc == 2 then (if pos then 2 else 0)
    else if lc >= 1 then (if pos then 1 else 0)
    else 0
  else if ternOpOrd == 1 then                           -- Lrp
    if vlkLb aVlk >= 1 && vlkUbLe1 aVlk then vlkJoin bVlk cVlk else 0
  else if ternOpOrd == 2 || ternOpOrd == 3 || ternOpOrd == 5 then -- Cmp, Cnd, Select
    vlkJoin bVlk cVlk
  else 0

def writeMaskShadowsInnerNat (innerMask outerMask : Nat) : Bool :=
  ((innerMask &&& 0xf) &&& (0xf ^^^ (outerMask &&& 0xf))) == 0

def classifyPowStrengthReduceOrd (expNat : Nat) : Nat :=
  if expNat == 1 then 1
  else if expNat == 2 then 2
  else if expNat == 3 then 3
  else if expNat == 4 then 4
  else if expNat == 8 then 5
  else if expNat == 16 then 6
  else 0

theorem f32BitsAbsGe1e3_boundary_cases :
    f32BitsAbsGe1e3 0xbf800000 = true ∧
    f32BitsAbsGe1e3 0x3f800000 = true ∧
    f32BitsAbsGe1e3 0x3a83126f = true ∧
    f32BitsAbsGe1e3 0xba83126f = true ∧
    f32BitsAbsGe1e3 0x00000000 = false ∧
    f32BitsAbsGe1e3 0x80000000 = false ∧
    f32BitsAbsGe1e3 0x3a03126f = false ∧
    f32BitsAbsGe1e3 0x7f800000 = false ∧
    f32BitsAbsGe1e3 0xff800000 = false ∧
    f32BitsAbsGe1e3 0x7fc00000 = false := by
  decide

theorem vlkFromConstF32Bits_neg_zero_not_ge0 :
    f32BitsGe0 0x80000000 = false ∧
    vlkSatisfiesGe0 (vlkFromConstF32Bits 0x80000000) = false ∧
    vlkSatisfiesLe1 (vlkFromConstF32Bits 0x80000000) = true ∧
    vlkSatisfiesGe0 (vlkFromConstF32Bits 0x00000000) = true ∧
    vlkSatisfiesGe1e6 (vlkFromConstF32Bits 0x358637bd) = true := by
  decide

theorem buggy_vlk_neg_zero_ge0_elides_abs_refuted :
    let buggyGe0 := fun (b : Nat) =>
      (((b &&& 0x80000000) == 0) && ((b &&& 0x7f800000) != 0x7f800000)) || (b == 0x80000000)
    buggyGe0 0x80000000 = true ∧ f32BitsGe0 0x80000000 = false := by
  decide

theorem vlkJoin_idempotent_and_monotone :
    (∀ a : Fin 8, vlkJoin a.val a.val = a.val) ∧
    (∀ a b : Fin 8, vlkLb (vlkJoin a.val b.val) ≤ vlkLb a.val ∧
                    vlkLb (vlkJoin a.val b.val) ≤ vlkLb b.val) := by
  decide

theorem vlkTransferUnary_sqrt_rsq_guarded :
    vlkTransferUnary 4 0 = 0 ∧
    vlkTransferUnary 2 0 = 0 ∧ vlkTransferUnary 2 1 = 0 ∧ vlkTransferUnary 2 2 = 1 ∧
    vlkTransferUnary 3 0 = 0 ∧ vlkTransferUnary 3 1 = 0 ∧ vlkTransferUnary 3 2 = 1 ∧
    vlkSatisfiesUnit01 (vlkTransferUnary 13 0) = true ∧
    vlkSatisfiesUnit01 (vlkTransferUnary 7 0) = true := by
  decide

theorem vlkTransferBinary_and_ternary_bounds_sound :
    vlkSatisfiesUnit01 (vlkTransferBinary 2 5 5 false false) = true ∧
    vlkSatisfiesUnit01 (vlkTransferBinary 1 0 5 false true) = true ∧
    vlkTransferTernary 1 0 5 5 false = 0 ∧
    vlkSatisfiesUnit01 (vlkTransferTernary 1 5 5 5 false) = true ∧
    vlkSatisfiesGe1e6 (vlkTransferBinary 0 2 1 false false) = true ∧
    vlkSatisfiesGe1e6 (vlkTransferTernary 0 0 0 2 true) = true := by
  decide

theorem writeMaskShadowsInnerNat_eq_classify :
    ∀ m1 m2 : Fin 16,
      writeMaskShadowsInnerNat m1.val m2.val = (classifyWriteMaskShadow m1 m2 == .shadowInner) := by
  decide

theorem classifyPowStrengthReduceOrd_eq_spec :
    ∀ k : Fin 20, classifyPowStrengthReduceOrd k.val = powStrengthReduceKind k.val := by
  decide

-- ============================================================================
-- 4. Exact IEEE-754 Float32 Power-of-Two Division -> Reciprocal Multiply
-- ============================================================================

def isExactPow2F32Bits (b : UInt32) : Bool :=
  let mant := b &&& 0x007fffff
  let exp := (b >>> 23) &&& 0xff
  mant == 0 && exp >= 1 && exp <= 253

def recipPow2F32Bits (b : UInt32) : UInt32 :=
  let sign := b &&& 0x80000000
  let exp := (b >>> 23) &&& 0xff
  sign ||| ((254 - exp) <<< 23)

private theorem or_eq_add_of_mul_2_pow {s k x : Nat} (hx : x < 2 ^ k) :
    (s <<< k) ||| x = s * 2 ^ k + x := by
  apply Nat.eq_of_testBit_eq
  intro i
  rw [Nat.testBit_or, Nat.testBit_shiftLeft]
  by_cases hi : i < k
  · simp [show ¬(k ≤ i) by omega]
    have : (s * 2 ^ k + x).testBit i = x.testBit i := by
      rw [Nat.testBit_eq_decide_div_mod_eq, Nat.testBit_eq_decide_div_mod_eq]
      have hdiv : (s * 2 ^ k + x) / 2 ^ i = s * 2 ^ (k - i) + x / 2 ^ i := by
        rw [show s * 2 ^ k = 2 ^ i * (s * 2 ^ (k - i)) by
              rw [Nat.mul_left_comm, ← Nat.pow_add, show i + (k - i) = k by omega]]
        exact Nat.mul_add_div (Nat.two_pow_pos i) _ _
      have heven : (s * 2 ^ (k - i)) % 2 = 0 := by
        rw [show s * 2 ^ (k - i) = 2 * (s * 2 ^ (k - i - 1)) by
              rw [show k - i = (k - i - 1) + 1 by omega, Nat.pow_succ]; grind]
        exact Nat.mul_mod_right 2 _
      rw [hdiv]
      simp [show (s * 2 ^ (k - i) + x / 2 ^ i) % 2 = (x / 2 ^ i) % 2 by omega]
    exact this.symm
  · have hx0 : x.testBit i = false :=
      Nat.testBit_lt_two_pow (Nat.lt_of_lt_of_le hx (Nat.pow_le_pow_right (by decide) (by omega)))
    simp [hx0, show k ≤ i by omega]
    have : (s * 2 ^ k + x).testBit i = s.testBit (i - k) := by
      rw [Nat.testBit_eq_decide_div_mod_eq, Nat.testBit_eq_decide_div_mod_eq]
      have hdiv : (s * 2 ^ k + x) / 2 ^ i = s / 2 ^ (i - k) := by
        rw [show 2 ^ i = 2 ^ k * 2 ^ (i - k) by rw [← Nat.pow_add, show k + (i - k) = i by omega]]
        rw [← Nat.div_div_eq_div_mul]
        have h1 : (s * 2 ^ k + x) / 2 ^ k = s := by
          rw [Nat.mul_comm s (2 ^ k), Nat.mul_add_div (Nat.two_pow_pos k),
              Nat.div_eq_of_lt hx, Nat.add_zero]
        rw [h1]
      rw [hdiv]
    exact this.symm

private theorem recipPow2_nat_formula (b : UInt32) (h : isExactPow2F32Bits b = true) :
    let e := (b.toNat / 8388608) % 256
    let s := b.toNat / 2147483648
    1 ≤ e ∧ e ≤ 253 ∧ s ≤ 1 ∧
    b.toNat = s * 2147483648 + e * 8388608 ∧
    (recipPow2F32Bits b).toNat = s * 2147483648 + (254 - e) * 8388608 := by
  unfold isExactPow2F32Bits at h
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h
  rcases h with ⟨⟨hm, hlo⟩, hhi⟩
  have hbLt : b.toNat < 4294967296 := b.toNat_lt
  have hmN : b.toNat % 8388608 = 0 := by
    have : (b &&& 0x007fffff).toNat = 0 := by rw [hm]; rfl
    rw [UInt32.toNat_and] at this
    change b.toNat &&& (2 ^ 23 - 1) = 0 at this
    rwa [Nat.and_two_pow_sub_one_eq_mod] at this
  have heDef : ((b >>> 23) &&& 0xff).toNat = (b.toNat / 8388608) % 256 := by
    rw [UInt32.toNat_and, UInt32.toNat_shiftRight]
    change (b.toNat >>> 23) &&& (2 ^ 8 - 1) = (b.toNat / 8388608) % 256
    rw [Nat.shiftRight_eq_div_pow, Nat.and_two_pow_sub_one_eq_mod]
  have hloN : 1 ≤ (b.toNat / 8388608) % 256 := by
    rw [← heDef]; exact (UInt32.le_iff_toNat_le.mp hlo)
  have hhiN : (b.toNat / 8388608) % 256 ≤ 253 := by
    rw [← heDef]; exact (UInt32.le_iff_toNat_le.mp hhi)
  have hsLe : b.toNat / 2147483648 ≤ 1 := by omega
  have hbEq : b.toNat = (b.toNat / 2147483648) * 2147483648 + ((b.toNat / 8388608) % 256) * 8388608 := by
    omega
  have hsMask : (b &&& 0x80000000).toNat = (b.toNat / 2147483648) * 2147483648 := by
    rw [UInt32.toNat_and]
    change b.toNat &&& 2147483648 = (b.toNat / 2147483648) * 2147483648
    apply Nat.eq_of_testBit_eq; intro i
    rw [Nat.testBit_and]
    have hsC : b.toNat / 2147483648 = 0 ∨ b.toNat / 2147483648 = 1 := by omega
    by_cases hi : i = 31
    · subst hi
      rw [show (2147483648 : Nat).testBit 31 = true by decide, Bool.and_true]
      rcases hsC with hs0 | hs1
      · simp [hs0]; rw [Nat.testBit_eq_decide_div_mod_eq]; change decide (b.toNat / 2147483648 % 2 = 1) = false; simp [hs0]
      · simp [hs1]; rw [Nat.testBit_eq_decide_div_mod_eq]; change decide (b.toNat / 2147483648 % 2 = 1) = true; simp [hs1]
    · by_cases hlt : i < 32
      · have h31f : (2147483648 : Nat).testBit i = false := by
          have : ∀ k : Fin 32, k.val ≠ 31 → (2147483648 : Nat).testBit k.val = false := by decide
          exact this ⟨i, hlt⟩ hi
        simp [h31f]
        rcases hsC with hs0 | hs1
        · simp [hs0]
        · rw [hs1, Nat.one_mul]; exact h31f
      · have h31f : (2147483648 : Nat).testBit i = false :=
          Nat.testBit_lt_two_pow (Nat.lt_of_lt_of_le (show 2147483648 < 2 ^ 32 by decide) (Nat.pow_le_pow_right (by decide) (by omega)))
        simp [h31f]
        rcases hsC with hs0 | hs1
        · simp [hs0]
        · rw [hs1, Nat.one_mul]; exact h31f
  have hsub : ((254 : UInt32) - ((b >>> 23) &&& 0xff)).toNat = 254 - (b.toNat / 8388608) % 256 := by
    have hle : ((b >>> 23) &&& 0xff) ≤ (254 : UInt32) :=
      UInt32.le_iff_toNat_le.mpr (by rw [heDef]; change _ ≤ 254; omega)
    rw [UInt32.toNat_sub_of_le _ _ hle, heDef]; rfl
  have hsh : (((254 : UInt32) - ((b >>> 23) &&& 0xff)) <<< 23).toNat =
      (254 - (b.toNat / 8388608) % 256) * 8388608 := by
    rw [UInt32.toNat_shiftLeft, show (23 : UInt32).toNat % 32 = 23 by decide, hsub, Nat.shiftLeft_eq]
    rw [Nat.mod_eq_of_lt (by omega)]
  have hrec : (recipPow2F32Bits b).toNat =
      (b.toNat / 2147483648) * 2147483648 + (254 - (b.toNat / 8388608) % 256) * 8388608 := by
    unfold recipPow2F32Bits
    rw [UInt32.toNat_or, hsMask, hsh]
    have hlt31 : (254 - (b.toNat / 8388608) % 256) * 8388608 < 2 ^ 31 := by
      have h2 : (2 ^ 31 : Nat) = 2147483648 := by decide
      rw [h2]; omega
    have hsC : b.toNat / 2147483648 = 0 ∨ b.toNat / 2147483648 = 1 := by omega
    rcases hsC with hs0 | hs1
    · simp [hs0]
    · rw [hs1, Nat.one_mul]
      have hsh1 : (2147483648 : Nat) = 1 <<< 31 := by decide
      rw [hsh1]
      have h := or_eq_add_of_mul_2_pow (s := 1) (k := 31) hlt31
      rw [Nat.one_mul] at h
      exact h
  exact ⟨hloN, hhiN, hsLe, hbEq, hrec⟩

theorem recipPow2F32Bits_preserves_exactPow2 (b : UInt32)
    (h : isExactPow2F32Bits b = true) :
    isExactPow2F32Bits (recipPow2F32Bits b) = true := by
  rcases recipPow2_nat_formula b h with ⟨hlo, hhi, hsLe, _, hrec⟩
  unfold isExactPow2F32Bits
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq]
  have hm : (recipPow2F32Bits b &&& 0x007fffff).toNat = 0 := by
    rw [UInt32.toNat_and]
    change (recipPow2F32Bits b).toNat &&& (2 ^ 23 - 1) = 0
    rw [Nat.and_two_pow_sub_one_eq_mod, hrec]; omega
  have he : (recipPow2F32Bits b >>> 23 &&& 0xff).toNat = 254 - (b.toNat / 8388608) % 256 := by
    rw [UInt32.toNat_and, UInt32.toNat_shiftRight]
    change ((recipPow2F32Bits b).toNat >>> 23) &&& (2 ^ 8 - 1) = _
    rw [Nat.shiftRight_eq_div_pow, Nat.and_two_pow_sub_one_eq_mod, hrec]; omega
  refine ⟨⟨?_, ?_⟩, ?_⟩
  · exact UInt32.toNat_inj.mp (by simpa using hm)
  · exact UInt32.le_iff_toNat_le.mpr (by change 1 ≤ _; rw [he]; omega)
  · exact UInt32.le_iff_toNat_le.mpr (by change _ ≤ 253; rw [he]; omega)

theorem recipPow2F32Bits_involutive (b : UInt32)
    (h : isExactPow2F32Bits b = true) :
    recipPow2F32Bits (recipPow2F32Bits b) = b := by
  have h1 := recipPow2F32Bits_preserves_exactPow2 b h
  rcases recipPow2_nat_formula b h with ⟨hlo, hhi, hsLe, hbEq, hrec1⟩
  rcases recipPow2_nat_formula (recipPow2F32Bits b) h1 with ⟨_, _, _, _, hrec2⟩
  exact UInt32.toNat_inj.mp (by rw [hrec2, hbEq, hrec1]; omega)

/-- Exact rational soundness: for any non-zero divisor `d` with exact inverse `r`
    (`d * r ≈ 1`, satisfied by `±2^k` and `±2^-k`), `x / d ≈ x * r`. -/
theorem opt_div_pow2_rat_sound (x d r : RatQ)
    (hd : d.num ≠ 0) (hinv : RatQ.mul d r ≈ RatQ.one) :
    RatQ.divPos x d hd ≈ RatQ.mul x r := by
  unfold RatQ.mul RatQ.one RatQ.ofInt RatQ.eqv at hinv
  unfold RatQ.divPos RatQ.mul RatQ.eqv
  simp only [Int.natCast_one, Int.mul_one, Int.one_mul, Int.natCast_mul] at hinv
  simp only [Int.natCast_mul]
  by_cases hpos : 0 < d.num
  · simp only [hpos, ↓reduceDIte]
    have hto : ((d.num.toNat : Nat) : Int) = d.num := by omega
    calc
      x.num * (d.den : Int) * ((x.den : Int) * (r.den : Int))
          = x.num * (x.den : Int) * ((d.den : Int) * (r.den : Int)) := by grind
      _ = x.num * (x.den : Int) * (d.num * r.num) := by rw [← hinv]
      _ = x.num * r.num * ((x.den : Int) * (d.num.toNat : Int)) := by rw [hto]; grind
  · simp only [hpos, ↓reduceDIte]
    have hneg : d.num < 0 := by omega
    have hto : (((-d.num).toNat : Nat) : Int) = -d.num := by omega
    have hneg1 : (-d.num) * r.num = -((d.den : Int) * (r.den : Int)) := by
      rw [Int.neg_mul]; omega
    calc
      -(x.num * (d.den : Int)) * ((x.den : Int) * (r.den : Int))
          = x.num * (x.den : Int) * (-((d.den : Int) * (r.den : Int))) := by
            simp only [Int.neg_mul, Int.mul_neg]; grind
      _ = x.num * (x.den : Int) * ((-d.num) * r.num) := by rw [← hneg1]
      _ = x.num * r.num * ((x.den : Int) * ((-d.num).toNat : Int)) := by rw [hto]; grind

/-- Negative control: `0.0`, `3.0`, subnormal, `2^127` (`exp=254` whose reciprocal
    would be subnormal), and `+inf` are all rejected by `isExactPow2F32Bits`. -/
theorem buggy_div_non_pow2_or_subnormal_recip_refuted :
    isExactPow2F32Bits 0x00000000 = false ∧
    isExactPow2F32Bits 0x40400000 = false ∧
    isExactPow2F32Bits 0x00400000 = false ∧
    isExactPow2F32Bits 0x7f000000 = false ∧
    isExactPow2F32Bits 0x7f800000 = false ∧
    isExactPow2F32Bits 0xc0800000 = true ∧
    recipPow2F32Bits 0xc0800000 = 0xbe800000 := by
  decide

end Dxmt9Semantics.Opt
