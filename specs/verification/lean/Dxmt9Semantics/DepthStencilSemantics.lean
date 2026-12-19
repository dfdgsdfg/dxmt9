import Dxmt9Semantics.StateFormatSemantics

/-!
# Depth/Stencil, Two-Sided Stencil & Write-Predicate Soundness (`R-VERIF-33`)

Formalizes the D3D9 → Metal depth-stencil translation contract (`Winding::Clockwise`):
- **R-VERIF-33.1**: Two-sided stencil (`D3DRS_TWOSIDEDSTENCILMODE`) is active **iff**
  `twoSided && cullMode == D3DCULL_NONE (1)`. Refutes the pre-fix bug in
  `dxmt9_pipeline_key.cpp:735` and `dxmt9_direct_metal_draw.mm:2655` that applied
  `CCW_STENCIL*` to back-facing triangles even when `D3DRS_CULLMODE == D3DCULL_CW`!
- **R-VERIF-33.2**: `D3DRS_ZENABLE == 0` forces `depthWrite = false` and
  `depthCompare = Always`. Full depth/stencil semantic preservation across both
  CW (front) and CCW (back) faces.
- **R-VERIF-33.3**: Exact `drawWritesStencilState`, `stencilTestIsAlwaysPass`, and
  `depthCanWrite` write-effect predicates (including invalid stencil op `0` → `Keep`
  and 8-bit `stencilWriteMask & 0xff` truncation).
-/

namespace Dxmt9Semantics.DepthStencil

open Dxmt9Semantics.StateFormat

-- ============================================================================
-- 1. Raw D3D9 Decoding & Effective Two-Sided Stencil Gate (`R-VERIF-33.1`)
-- ============================================================================

/-- `D3DCULL_NONE = 1`, `D3DCULL_CW = 2`, `D3DCULL_CCW = 3`. -/
def kD3dCullNone : Nat := 1
def kD3dCullCw : Nat := 2
def kD3dCullCcw : Nat := 3

/-- D3D9 `D3DRS_TWOSIDEDSTENCILMODE` specification: CCW stencil operations apply
    **only** when `D3DRS_CULLMODE == D3DCULL_NONE (1)`. -/
def effectiveTwoSidedStencil (twoSided : Bool) (cullMode : Nat) : Bool :=
  twoSided && (cullMode == kD3dCullNone)

/-- Raw D3D9 `D3DCMPFUNC` (`1..8`) → `D3dCompare` (invalid defaults to `always`). -/
def decodeD3dCompare (raw : Nat) : D3dCompare :=
  match raw with
  | 1 => .never
  | 2 => .less
  | 3 => .equal
  | 4 => .lessEqual
  | 5 => .greater
  | 6 => .notEqual
  | 7 => .greaterEqual
  | _ => .always

/-- Raw D3D9 `D3DSTENCILOP` (`1..8`) → `D3dStencilOp` (invalid defaults to `keep`). -/
def decodeD3dStencilOp (raw : Nat) : D3dStencilOp :=
  match raw with
  | 1 => .keep
  | 2 => .zero
  | 3 => .replace
  | 4 => .incrSat
  | 5 => .decrSat
  | 6 => .invert
  | 7 => .incr
  | 8 => .decr
  | _ => .keep

/-- A raw D3D9 stencil op can mutate the stencil buffer iff it decodes to non-`Keep`
    (i.e. raw value in `2..8`; note `0` decodes to `Keep` and cannot mutate!). -/
def stencilOpIsMutating (rawOp : Nat) : Bool :=
  decodeD3dStencilOp rawOp != .keep

-- ============================================================================
-- 2. Independent D3D9 & Metal Depth/Stencil Operational Semantics
-- ============================================================================

structure StencilFaceOps where
  func : Nat
  failOp : Nat
  zFailOp : Nat
  passOp : Nat
  deriving DecidableEq, Repr

structure D3dDepthStencilState where
  hasDepth : Bool
  zEnable : Bool
  zWriteEnable : Bool
  zFunc : Nat
  stencilEnable : Bool
  twoSided : Bool
  cullMode : Nat
  readMask : Nat
  writeMask : Nat
  front : StencilFaceOps
  ccw : StencilFaceOps
  deriving DecidableEq, Repr

/-- Triangle facing in screen space (with `MTLWindingClockwise`: CW = front, CCW = back). -/
inductive FaceWinding where
  | cw
  | ccw
  deriving DecidableEq, Repr

/-- Is a triangle with `face` surviving backface culling under `cullMode`? -/
def faceSurvivesCull (cullMode : Nat) (face : FaceWinding) : Bool :=
  match cullMode, face with
  | 2, .cw => false   -- D3DCULL_CW culls CW
  | 3, .ccw => false  -- D3DCULL_CCW culls CCW
  | _, _ => true

/-- Effective D3D9 stencil face ops selected for a surviving triangle. -/
def semD3d9FaceStencilOps (s : D3dDepthStencilState) (face : FaceWinding) : StencilFaceOps :=
  match face with
  | .cw => s.front
  | .ccw => if effectiveTwoSidedStencil s.twoSided s.cullMode then s.ccw else s.front

/-- Independent D3D9 stencil test outcome for a surviving triangle. -/
def semD3d9StencilPass (s : D3dDepthStencilState) (face : FaceWinding)
    (refVal bufVal : Nat) : Bool :=
  if !s.stencilEnable then true
  else
    let ops := semD3d9FaceStencilOps s face
    let mask := s.readMask &&& 0xff
    evalD3d9Compare (decodeD3dCompare ops.func) (Int.ofNat (refVal &&& mask))
      (Int.ofNat (bufVal &&& mask))

/-- Independent D3D9 stencil write value for a surviving triangle given `(sPass, zPass)`. -/
def semD3d9StencilWrite (s : D3dDepthStencilState) (face : FaceWinding)
    (sPass zPass : Bool) (refVal bufVal : Nat) : Nat :=
  if !s.stencilEnable then bufVal
  else
    let ops := semD3d9FaceStencilOps s face
    let op :=
      if !sPass then decodeD3dStencilOp ops.failOp
      else if !zPass then decodeD3dStencilOp ops.zFailOp
      else decodeD3dStencilOp ops.passOp
    let nextVal := evalD3d9StencilOp op (bufVal &&& 0xff) (refVal &&& 0xff)
    let wm := s.writeMask &&& 0xff
    ((bufVal &&& (0xff ^^^ wm)) ||| (nextVal &&& wm)) &&& 0xff

/-- Independent D3D9 depth test & write outcome. -/
def semD3d9DepthPass (s : D3dDepthStencilState) (srcZ dstZ : Int) : Bool :=
  if !(s.hasDepth && s.zEnable) then true
  else evalD3d9Compare (decodeD3dCompare s.zFunc) srcZ dstZ

def semD3d9DepthWrites (s : D3dDepthStencilState) : Bool :=
  s.hasDepth && s.zEnable && s.zWriteEnable

-- Metal descriptor model (`Winding::Clockwise` ⇒ front = CW, back = CCW)
structure MetalStencilFaceDesc where
  enabled : Bool
  compare : MetalCompare
  failOp : MetalStencilOp
  zFailOp : MetalStencilOp
  passOp : MetalStencilOp
  readMask : Nat
  writeMask : Nat
  deriving DecidableEq, Repr

structure MetalDepthStencilDesc where
  depthWrite : Bool
  depthCompare : MetalCompare
  front : MetalStencilFaceDesc
  back : MetalStencilFaceDesc
  deriving DecidableEq, Repr

/-- Translated Metal depth-stencil descriptor (`R-VERIF-33`). -/
def translateDepthStencil (s : D3dDepthStencilState) : MetalDepthStencilDesc :=
  let zOn := s.hasDepth && s.zEnable
  let mkFace (ops : StencilFaceOps) : MetalStencilFaceDesc :=
    { enabled := s.stencilEnable
    , compare := toMetalCompare (decodeD3dCompare ops.func)
    , failOp := toMetalStencilOp (decodeD3dStencilOp ops.failOp)
    , zFailOp := toMetalStencilOp (decodeD3dStencilOp ops.zFailOp)
    , passOp := toMetalStencilOp (decodeD3dStencilOp ops.passOp)
    , readMask := s.readMask &&& 0xff
    , writeMask := s.writeMask &&& 0xff
    }
  let frontDesc := mkFace s.front
  let backDesc :=
    if effectiveTwoSidedStencil s.twoSided s.cullMode then mkFace s.ccw else frontDesc
  { depthWrite := zOn && s.zWriteEnable
  , depthCompare := if zOn then toMetalCompare (decodeD3dCompare s.zFunc) else .always
  , front := frontDesc
  , back := backDesc
  }

/-- Independent Metal stencil test under `MTLWindingClockwise`. -/
def semMetalStencilPass (d : MetalDepthStencilDesc) (face : FaceWinding)
    (refVal bufVal : Nat) : Bool :=
  let f := match face with | .cw => d.front | .ccw => d.back
  if !f.enabled then true
  else
    evalMetalCompare f.compare (Int.ofNat (refVal &&& f.readMask))
      (Int.ofNat (bufVal &&& f.readMask))

/-- Independent Metal stencil write under `MTLWindingClockwise`. -/
def semMetalStencilWrite (d : MetalDepthStencilDesc) (face : FaceWinding)
    (sPass zPass : Bool) (refVal bufVal : Nat) : Nat :=
  let f := match face with | .cw => d.front | .ccw => d.back
  if !f.enabled then bufVal
  else
    let op := if !sPass then f.failOp else if !zPass then f.zFailOp else f.passOp
    let nextVal := evalMetalStencilOp op (bufVal &&& 0xff) (refVal &&& 0xff)
    ((bufVal &&& (0xff ^^^ f.writeMask)) ||| (nextVal &&& f.writeMask)) &&& 0xff

def semMetalDepthPass (d : MetalDepthStencilDesc) (srcZ dstZ : Int) : Bool :=
  evalMetalCompare d.depthCompare srcZ dstZ

-- ============================================================================
-- 3. Reflected Write/Pass Predicates (`R-VERIF-33.3`)
-- ============================================================================

def drawWritesStencilState (stencilEnable : Bool) (stencilWriteMask : Nat)
    (failOp zFailOp passOp : Nat) (twoSided : Bool) (cullMode : Nat)
    (ccwFailOp ccwZFailOp ccwPassOp : Nat) : Bool :=
  if !stencilEnable || (stencilWriteMask &&& 0xff) == 0 then false
  else
    let frontWrites :=
      stencilOpIsMutating failOp || stencilOpIsMutating zFailOp || stencilOpIsMutating passOp
    let backWrites :=
      effectiveTwoSidedStencil twoSided cullMode &&
      (stencilOpIsMutating ccwFailOp || stencilOpIsMutating ccwZFailOp || stencilOpIsMutating ccwPassOp)
    frontWrites || backWrites

def stencilTestIsAlwaysPass (stencilEnable : Bool) (stencilFunc : Nat)
    (twoSided : Bool) (cullMode : Nat) (ccwFunc : Nat) : Bool :=
  if !stencilEnable then true
  else if decodeD3dCompare stencilFunc != .always then false
  else !effectiveTwoSidedStencil twoSided cullMode || decodeD3dCompare ccwFunc == .always

def depthCanWrite (hasDepth zEnable zWriteEnable : Bool) : Bool :=
  hasDepth && zEnable && zWriteEnable

-- ============================================================================
-- 4. Proved Theorems (`R-VERIF-33.1`–`33.3`)
-- ============================================================================

/-- **R-VERIF-33.1 (1)**: Two-sided stencil activates iff `twoSided = true` AND
    `cullMode = D3DCULL_NONE (1)`. -/
theorem effective_two_sided_stencil_requires_cull_none (twoSided : Bool) (cullMode : Nat) :
    effectiveTwoSidedStencil twoSided cullMode = true ↔
      (twoSided = true ∧ cullMode = kD3dCullNone) := by
  unfold effectiveTwoSidedStencil
  simp [Bool.and_eq_true, beq_iff_eq]

/-- **R-VERIF-33.1 (2) — Negative Control**: Refutes the pre-fix translation that
    checked `twoSided` without `cullMode == D3DCULL_NONE`. Under `D3DCULL_CW (2)`,
    CW faces are culled and CCW faces survive; the buggy code applied `CCW_STENCIL_PASS`
    (`Zero`) instead of `D3DRS_STENCIL_PASS` (`Replace`), corrupting the stencil buffer! -/
theorem buggy_twosided_stencil_ignores_cull_mode_refuted :
    let s : D3dDepthStencilState :=
      { hasDepth := true, zEnable := true, zWriteEnable := true, zFunc := 4
      , stencilEnable := true, twoSided := true, cullMode := kD3dCullCw
      , readMask := 0xff, writeMask := 0xff
      , front := { func := 8, failOp := 1, zFailOp := 1, passOp := 3 } -- Replace
      , ccw   := { func := 8, failOp := 1, zFailOp := 1, passOp := 2 } -- Zero
      }
    -- Buggy translation ignores cullMode and puts ccw (Zero) on back face:
    let buggyBackOp := toMetalStencilOp (decodeD3dStencilOp s.ccw.passOp)
    let fixedBackOp := (translateDepthStencil s).back.passOp
    faceSurvivesCull s.cullMode .ccw = true ∧
    semD3d9StencilWrite s .ccw true true 42 0 = 42 ∧
    semMetalStencilWrite (translateDepthStencil s) .ccw true true 42 0 = 42 ∧
    buggyBackOp ≠ fixedBackOp := by
  decide

/-- **R-VERIF-33.2 (1)**: When `hasDepth = false` or `zEnable = false`, Metal
    `depthWrite = false` and `depthCompare = .always`. -/
theorem depth_disabled_forces_no_write_and_always_compare (s : D3dDepthStencilState)
    (hOff : s.hasDepth = false ∨ s.zEnable = false) :
    (translateDepthStencil s).depthWrite = false ∧
    (translateDepthStencil s).depthCompare = .always := by
  unfold translateDepthStencil
  rcases hOff with h | h <;> simp [h]

/-- **R-VERIF-33.2 (2) — Main Semantic Preservation**:
    For ALL depth-stencil states, face windings, depth values, and stencil values,
    `translateDepthStencil` preserves `Sem_D3D9` depth pass, depth write, stencil pass,
    and stencil write bit-identically! -/
theorem depth_stencil_translation_preserves_d3d9 (s : D3dDepthStencilState)
    (face : FaceWinding) (srcZ dstZ : Int) (sPass zPass : Bool) (refVal bufVal : Nat) :
    semMetalDepthPass (translateDepthStencil s) srcZ dstZ = semD3d9DepthPass s srcZ dstZ ∧
    (translateDepthStencil s).depthWrite = semD3d9DepthWrites s ∧
    semMetalStencilPass (translateDepthStencil s) face refVal bufVal =
      semD3d9StencilPass s face refVal bufVal ∧
    semMetalStencilWrite (translateDepthStencil s) face sPass zPass refVal bufVal =
      semD3d9StencilWrite s face sPass zPass refVal bufVal := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · unfold semMetalDepthPass semD3d9DepthPass translateDepthStencil
    cases h : (s.hasDepth && s.zEnable)
    · rfl
    · simp [compare_function_preserves_d3d9]
  · unfold semD3d9DepthWrites translateDepthStencil
    rfl
  · unfold semMetalStencilPass semD3d9StencilPass semD3d9FaceStencilOps translateDepthStencil
    cases face
    · dsimp only
      cases s.stencilEnable
      · rfl
      · simp [compare_function_preserves_d3d9]
    · dsimp only
      cases h2 : effectiveTwoSidedStencil s.twoSided s.cullMode
      · cases s.stencilEnable
        · rfl
        · simp [compare_function_preserves_d3d9]
      · cases s.stencilEnable
        · rfl
        · simp [compare_function_preserves_d3d9]
  · unfold semMetalStencilWrite semD3d9StencilWrite semD3d9FaceStencilOps translateDepthStencil
    cases face
    · dsimp only
      cases s.stencilEnable
      · rfl
      · cases sPass <;> cases zPass <;> simp [stencil_operation_preserves_d3d9]
    · dsimp only
      cases h2 : effectiveTwoSidedStencil s.twoSided s.cullMode
      · cases s.stencilEnable
        · rfl
        · cases sPass <;> cases zPass <;> simp [stencil_operation_preserves_d3d9]
      · cases s.stencilEnable
        · rfl
        · cases sPass <;> cases zPass <;> simp [stencil_operation_preserves_d3d9]

private theorem keep_write_identity (bufVal wm : Nat) (hBuf : bufVal < 256) :
    ((bufVal &&& (0xff ^^^ (wm &&& 0xff))) ||| ((bufVal &&& 0xff) &&& (wm &&& 0xff))) &&& 0xff =
      bufVal := by
  apply Nat.eq_of_testBit_eq
  intro i
  simp only [Nat.testBit_and, Nat.testBit_or, Nat.testBit_xor]
  by_cases hi : i < 8
  · have hff : (0xff : Nat).testBit i = true := by
      have : ∀ k : Fin 8, (0xff : Nat).testBit k.val = true := by decide
      exact this ⟨i, hi⟩
    rw [hff]
    cases (bufVal.testBit i) <;> cases (wm.testBit i) <;> simp
  · have hff : (0xff : Nat).testBit i = false := Nat.testBit_lt_two_pow (by
      have h8 : 2 ^ 8 ≤ 2 ^ i := Nat.pow_le_pow_right (by omega) (by omega)
      omega)
    have hb : bufVal.testBit i = false := Nat.testBit_lt_two_pow (by
      have h8 : 2 ^ 8 ≤ 2 ^ i := Nat.pow_le_pow_right (by omega) (by omega)
      omega)
    simp [hff, hb]

private theorem zero_mask_write_identity (bufVal nextVal : Nat) (hBuf : bufVal < 256) :
    ((bufVal &&& (0xff ^^^ 0)) ||| (nextVal &&& 0)) &&& 0xff = bufVal := by
  have h := keep_write_identity bufVal 0 hBuf
  simp at h ⊢
  exact h

/-- **R-VERIF-33.3 (1) — Stencil Write-Predicate Soundness**:
    Whenever `drawWritesStencilState` returns `false`, `semD3d9StencilWrite` is guaranteed
    to leave every 8-bit stencil value `bufVal < 256` **completely unchanged** for both
    CW and CCW faces and all `(sPass, zPass)` outcomes! -/
theorem stencil_can_write_sound (s : D3dDepthStencilState) (face : FaceWinding)
    (sPass zPass : Bool) (refVal bufVal : Nat) (hBuf : bufVal < 256)
    (hNoWrite : drawWritesStencilState s.stencilEnable s.writeMask
      s.front.failOp s.front.zFailOp s.front.passOp s.twoSided s.cullMode
      s.ccw.failOp s.ccw.zFailOp s.ccw.passOp = false) :
    semD3d9StencilWrite s face sPass zPass refVal bufVal = bufVal := by
  unfold drawWritesStencilState at hNoWrite
  unfold semD3d9StencilWrite semD3d9FaceStencilOps
  cases hEn : s.stencilEnable
  · simp
  · simp only [hEn, Bool.not_true, Bool.false_or] at hNoWrite
    by_cases hWm : (s.writeMask &&& 0xff) = 0
    · simp only [hWm, evalD3d9StencilOp]
      exact zero_mask_write_identity bufVal _ hBuf
    · have hWmB : ((s.writeMask &&& 0xff) == 0) = false := beq_false_of_ne hWm
      simp only [hWmB, Bool.false_eq_true, ↓reduceIte, Bool.or_eq_false_iff,
        Bool.and_eq_false_iff] at hNoWrite
      obtain ⟨⟨⟨hF1, hF2⟩, hF3⟩, hBack⟩ := hNoWrite
      unfold stencilOpIsMutating at hF1 hF2 hF3
      have hf1 : decodeD3dStencilOp s.front.failOp = .keep := by simpa using hF1
      have hf2 : decodeD3dStencilOp s.front.zFailOp = .keep := by simpa using hF2
      have hf3 : decodeD3dStencilOp s.front.passOp = .keep := by simpa using hF3
      cases face
      · dsimp only
        cases sPass <;> cases zPass <;> simp [hf1, hf2, hf3, evalD3d9StencilOp] <;>
          exact keep_write_identity bufVal s.writeMask hBuf
      · dsimp only
        cases h2 : effectiveTwoSidedStencil s.twoSided s.cullMode
        · cases sPass <;> cases zPass <;> simp [hf1, hf2, hf3, evalD3d9StencilOp] <;>
            exact keep_write_identity bufVal s.writeMask hBuf
        · simp only [h2, Bool.true_eq_false, false_or] at hBack
          obtain ⟨⟨hC1, hC2⟩, hC3⟩ := hBack
          unfold stencilOpIsMutating at hC1 hC2 hC3
          have hc1 : decodeD3dStencilOp s.ccw.failOp = .keep := by simpa using hC1
          have hc2 : decodeD3dStencilOp s.ccw.zFailOp = .keep := by simpa using hC2
          have hc3 : decodeD3dStencilOp s.ccw.passOp = .keep := by simpa using hC3
          cases sPass <;> cases zPass <;> simp [hc1, hc2, hc3, evalD3d9StencilOp] <;>
            exact keep_write_identity bufVal s.writeMask hBuf

/-- **R-VERIF-33.3 (2) — Stencil Always-Pass Soundness**:
    Whenever `stencilTestIsAlwaysPass` returns `true`, every triangle unconditionally
    passes the D3D9 stencil compare test on both CW and CCW faces. -/
theorem stencil_always_pass_sound (s : D3dDepthStencilState) (face : FaceWinding)
    (refVal bufVal : Nat)
    (hAlways : stencilTestIsAlwaysPass s.stencilEnable s.front.func
      s.twoSided s.cullMode s.ccw.func = true) :
    semD3d9StencilPass s face refVal bufVal = true := by
  unfold stencilTestIsAlwaysPass at hAlways
  unfold semD3d9StencilPass semD3d9FaceStencilOps
  cases hEn : s.stencilEnable
  · simp
  · simp only [hEn, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hAlways
    by_cases hFront : decodeD3dCompare s.front.func = .always
    · have hFrontNe : (decodeD3dCompare s.front.func != .always) = false := by simp [hFront]
      simp only [hFrontNe, Bool.false_eq_true, ↓reduceIte] at hAlways
      cases face
      · simp [hFront, evalD3d9Compare]
      · dsimp only
        cases h2 : effectiveTwoSidedStencil s.twoSided s.cullMode
        · simp [hFront, evalD3d9Compare]
        · simp only [h2, Bool.not_true, Bool.false_or, beq_iff_eq] at hAlways
          simp [hAlways, evalD3d9Compare]
    · have hFrontNe : (decodeD3dCompare s.front.func != .always) = true := by
        simp [bne_iff_ne, hFront]
      simp [hFrontNe] at hAlways

/-- **R-VERIF-33.3 (3)**: Invalid stencil op `0` decodes to `Keep` and is non-mutating,
    and `depthCanWrite` matches `semD3d9DepthWrites` exactly. -/
theorem invalid_stencil_op_zero_is_keep_and_depth_write_exact (s : D3dDepthStencilState) :
    stencilOpIsMutating 0 = false ∧
    depthCanWrite s.hasDepth s.zEnable s.zWriteEnable = semD3d9DepthWrites s := by
  exact ⟨rfl, rfl⟩

/-- **R-VERIF-33.3 (4)**: Stencil read/write masks operate strictly on the low 8 bits. -/
theorem stencil_mask_truncation_8bit (s : D3dDepthStencilState) :
    (translateDepthStencil s).front.readMask < 256 ∧
    (translateDepthStencil s).front.writeMask < 256 ∧
    (translateDepthStencil s).back.readMask < 256 ∧
    (translateDepthStencil s).back.writeMask < 256 := by
  unfold translateDepthStencil
  have hMod : ∀ x : Nat, (x &&& 0xff) < 256 := by
    intro x
    have h := Nat.and_le_right (n := x) (m := 0xff)
    omega
  cases effectiveTwoSidedStencil s.twoSided s.cullMode <;>
    exact ⟨hMod _, hMod _, hMod _, hMod _⟩

end Dxmt9Semantics.DepthStencil
