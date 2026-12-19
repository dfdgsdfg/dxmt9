/-!
# D3D9 Transform Matrix Stack, `MultiplyTransform` & Normal Matrix Algebra (`R-VERIF-40`)

Exact ring-level 4×4 matrix verification for D3D9 row-vector transformations (`v' = v * M`):
- **R-VERIF-40.1**: 4×4 matrix multiplication associativity, identity unit laws,
  and row-vector associativity `(v * A) * B = v * (A * B)` proving exact equivalence
  between sequential CPU `ProcessVertices` (`(v * W) * V * P`) and GPU FFP
  pre-multiplied `v * ((W * V) * P)`.
- **R-VERIF-40.2**: D3D9 `IDirect3DDevice9::MultiplyTransform(state, pM)` MUST left-multiply
  `M_new = pM * cur` so `v * M_new = (v * pM) * cur` (applying the new local transform
  `pM` first in row-vector convention). Refutes the pre-fix reversed `cur * pM` bug
  in `src/d3d9/pe/d3d9_pe_device.cpp:2008`!
- **R-VERIF-40.3**: Normal matrix `(WorldView)^{-T}` orthogonality preservation
  `(t * M) · (n * M^{-T}) = t · n`, transpose involutivity & anti-multiplicativity,
  and injective D3D9 transform state slot routing.
-/

namespace Dxmt9Semantics.TransformMatrix

-- ============================================================================
-- 1. Exact 4×4 Row-Major Matrix & Row-Vector Algebra over `Int`
-- ============================================================================

abbrev Vec4 := Fin 4 → Int
abbrev Mat4 := Fin 4 → Fin 4 → Int

def sum4 (f : Fin 4 → Int) : Int :=
  f 0 + f 1 + f 2 + f 3

def dot4 (u v : Vec4) : Int :=
  sum4 (fun i => u i * v i)

def matId : Mat4 := fun r c => if r == c then 1 else 0

def matTranspose (m : Mat4) : Mat4 := fun r c => m c r

def matMul (a b : Mat4) : Mat4 := fun r c =>
  sum4 (fun k => a r k * b k c)

/-- D3D9 row-vector × row-major matrix product `(v * M)[c] = ∑_k v[k] * M[k][c]`. -/
def vecMulMat (v : Vec4) (m : Mat4) : Vec4 := fun c =>
  sum4 (fun k => v k * m k c)

/-- Canonical D3D9 `MultiplyTransform(state, pM)` order (MSDN / DXVK):
    `M_new = pM * cur`, so `v * M_new = (v * pM) * cur`. -/
def d3d9MultiplyTransform (cur arg : Mat4) : Mat4 :=
  matMul arg cur

/-- Concrete 3D translation matrix in D3D9 row-major convention (translation in row 3). -/
def matTranslate (tx ty tz : Int) : Mat4 := fun r c =>
  match r.val, c.val with
  | 0, 0 | 1, 1 | 2, 2 | 3, 3 => 1
  | 3, 0 => tx
  | 3, 1 => ty
  | 3, 2 => tz
  | _, _ => 0

/-- Concrete 3D scale matrix (preserves `w = 1`). -/
def matScale3D (sx sy sz : Int) : Mat4 := fun r c =>
  match r.val, c.val with
  | 0, 0 => sx
  | 1, 1 => sy
  | 2, 2 => sz
  | 3, 3 => 1
  | _, _ => 0

-- ============================================================================
-- 2. D3D9 `D3DTRANSFORMSTATETYPE` Slot Classifier
-- ============================================================================

inductive TransformSlot where
  | view
  | projection
  | texture (stage : Nat)
  | world (index : Nat)
  deriving DecidableEq, Repr

/-- Map D3D9 `D3DTRANSFORMSTATETYPE` raw ID to canonical disjoint transform slot.
    `VIEW = 2`, `PROJECTION = 3`, `TEXTURE0..7 = 16..23`, `WORLDMATRIX(0..255) = 256..511`. -/
def classifyTransformState (rawState : Nat) : Option TransformSlot :=
  if rawState == 2 then some .view
  else if rawState == 3 then some .projection
  else if 16 ≤ rawState && rawState ≤ 23 then some (.texture (rawState - 16))
  else if 256 ≤ rawState && rawState ≤ 511 then some (.world (rawState - 256))
  else none

-- ============================================================================
-- 3. Algebraic Helpers & Proved Theorems (`R-VERIF-40.1`–`40.3`)
-- ============================================================================

private theorem sum4_mul_right (f : Fin 4 → Int) (x : Int) :
    sum4 f * x = sum4 (fun i => f i * x) := by
  unfold sum4
  rw [Int.add_mul, Int.add_mul, Int.add_mul]

private theorem sum4_mul_left (x : Int) (f : Fin 4 → Int) :
    x * sum4 f = sum4 (fun i => x * f i) := by
  unfold sum4
  rw [Int.mul_add, Int.mul_add, Int.mul_add]

private theorem sum4_comm (f : Fin 4 → Fin 4 → Int) :
    sum4 (fun i => sum4 (fun j => f i j)) = sum4 (fun j => sum4 (fun i => f i j)) := by
  unfold sum4
  dsimp only
  omega

private theorem sum4_congr {f g : Fin 4 → Int} (h : ∀ i, f i = g i) :
    sum4 f = sum4 g := by
  unfold sum4
  rw [h 0, h 1, h 2, h 3]

/-- **R-VERIF-40.1 (1)**: 4×4 matrix multiplication is universally associative. -/
theorem mat4_mul_assoc (a b c : Mat4) :
    matMul (matMul a b) c = matMul a (matMul b c) := by
  funext r col
  unfold matMul
  have hL : sum4 (fun k => sum4 (fun j => a r j * b j k) * c k col) =
      sum4 (fun k => sum4 (fun j => a r j * (b j k * c k col))) :=
    sum4_congr fun k => by
      rw [sum4_mul_right]
      exact sum4_congr fun j => Int.mul_assoc (a r j) (b j k) (c k col)
  have hR : sum4 (fun j => a r j * sum4 (fun k => b j k * c k col)) =
      sum4 (fun j => sum4 (fun k => a r j * (b j k * c k col))) :=
    sum4_congr fun j => sum4_mul_left (a r j) _
  rw [hL, hR, sum4_comm]

/-- **R-VERIF-40.1 (2)**: `matId` is an exact left and right multiplicative identity. -/
theorem mat4_identity_left_right (m : Mat4) :
    matMul matId m = m ∧ matMul m matId = m := by
  constructor
  · funext r c
    unfold matMul matId sum4
    match r with
    | ⟨0, _⟩ | ⟨1, _⟩ | ⟨2, _⟩ | ⟨3, _⟩ => simp
  · funext r c
    unfold matMul matId sum4
    match c with
    | ⟨0, _⟩ | ⟨1, _⟩ | ⟨2, _⟩ | ⟨3, _⟩ => simp

/-- **R-VERIF-40.1 (3)**: Row-vector multiplication associates with matrix multiplication:
    `(v * A) * B = v * (A * B)`. Directly proves CPU `ProcessVertices` `(v * W) * V * P`
    equals GPU FFP `v * ((W * V) * P)`! -/
theorem vec_mul_mat_assoc (v : Vec4) (a b : Mat4) :
    vecMulMat (vecMulMat v a) b = vecMulMat v (matMul a b) := by
  funext c
  unfold vecMulMat matMul
  have hL : sum4 (fun k => sum4 (fun j => v j * a j k) * b k c) =
      sum4 (fun k => sum4 (fun j => v j * (a j k * b k c))) :=
    sum4_congr fun k => by
      rw [sum4_mul_right]
      exact sum4_congr fun j => Int.mul_assoc (v j) (a j k) (b k c)
  have hR : sum4 (fun j => v j * sum4 (fun k => a j k * b k c)) =
      sum4 (fun j => sum4 (fun k => v j * (a j k * b k c))) :=
    sum4_congr fun j => sum4_mul_left (v j) _
  rw [hL, hR, sum4_comm]

/-- **R-VERIF-40.2 (1)**: `d3d9MultiplyTransform cur arg = arg * cur` applies the new
    local transform `arg` FIRST and the prior transform `cur` SECOND in row-vector math! -/
theorem d3d9_multiply_transform_applies_arg_first (v : Vec4) (cur arg : Mat4) :
    vecMulMat v (d3d9MultiplyTransform cur arg) = vecMulMat (vecMulMat v arg) cur := by
  unfold d3d9MultiplyTransform
  exact (vec_mul_mat_assoc v arg cur).symm

/-- **R-VERIF-40.2 (2) — Negative Control (Bug #1 Refutation)**:
    Refutes pre-fix `d3d9_pe_device.cpp:2008` (`cur * arg`) on `cur = Translate(10, 0, 0)`,
    `arg = Scale3D(2, 2, 2)`, `v = (1, 0, 0, 1)`:
    - Correct `d3d9MultiplyTransform` (`arg * cur`): scales `(1,0,0)` to `(2,0,0)`, then
      translates by `+10` → `(12, 0, 0, 1)`.
    - Buggy `cur * arg`: translates first and scales translation → `(22, 0, 0, 1)`! -/
theorem buggy_right_multiply_transform_scales_translation_refuted :
    let cur := matTranslate 10 0 0
    let arg := matScale3D 2 2 2
    let v : Vec4 := fun i => match i.val with | 0 => 1 | 3 => 1 | _ => 0
    vecMulMat v (d3d9MultiplyTransform cur arg) 0 = 12 ∧
    vecMulMat v (matMul cur arg) 0 = 22 ∧
    d3d9MultiplyTransform cur arg 3 0 = 10 ∧
    matMul cur arg 3 0 = 20 := by
  decide

/-- **R-VERIF-40.3 (1) — Normal Matrix `(WV)^{-T}` Orthogonality Invariance**:
    For ANY invertible 4×4 matrix `M` (`M * invM = I`), ANY tangent `t`, and ANY normal `n`,
    `(t * M) · (n * invM^T) = t · n`! Thus orthogonality `t · n = 0` is strictly preserved! -/
theorem normal_matrix_preserves_orthogonality (m invM : Mat4) (hInv : matMul m invM = matId)
    (t n : Vec4) :
    dot4 (vecMulMat t m) (vecMulMat n (matTranspose invM)) = dot4 t n := by
  unfold dot4 vecMulMat matTranspose
  have hStep1 :
      sum4 (fun c => sum4 (fun i => t i * m i c) * sum4 (fun j => n j * invM c j)) =
      sum4 (fun c => sum4 (fun i => sum4 (fun j => (t i * n j) * (m i c * invM c j)))) :=
    sum4_congr fun c => by
      rw [sum4_mul_right]
      exact sum4_congr fun i => by
        rw [sum4_mul_left]
        exact sum4_congr fun j => by
          have hAssoc : (t i * m i c) * (n j * invM c j) = (t i * n j) * (m i c * invM c j) := by
            rw [Int.mul_assoc, ← Int.mul_assoc (m i c), Int.mul_comm (m i c) (n j),
              Int.mul_assoc (n j), ← Int.mul_assoc]
          exact hAssoc
  rw [hStep1, sum4_comm]
  have hSwap2 :
      sum4 (fun i => sum4 (fun c => sum4 (fun j => (t i * n j) * (m i c * invM c j)))) =
      sum4 (fun i => sum4 (fun j => (t i * n j) * matMul m invM i j)) :=
    sum4_congr fun i => by
      rw [sum4_comm]
      exact sum4_congr fun j => by
        unfold matMul
        rw [sum4_mul_left]
  rw [hSwap2, hInv]
  exact sum4_congr fun i => by
    unfold matId sum4
    match i with
    | ⟨0, _⟩ | ⟨1, _⟩ | ⟨2, _⟩ | ⟨3, _⟩ => simp

/-- **R-VERIF-40.3 (2)**: Matrix transpose is involutive and anti-multiplicative:
    `(M^T)^T = M` and `(A * B)^T = B^T * A^T`. -/
theorem mat4_transpose_involutive_and_antimultiplicative (a b : Mat4) :
    matTranspose (matTranspose a) = a ∧
    matTranspose (matMul a b) = matMul (matTranspose b) (matTranspose a) := by
  constructor
  · funext r c; rfl
  · funext r c
    unfold matTranspose matMul
    exact sum4_congr fun k => Int.mul_comm (a c k) (b k r)

/-- **R-VERIF-40.3 (3)**: `classifyTransformState` is injective on all valid D3D9
    transform state IDs (`VIEW=2`, `PROJ=3`, `TEX0..7=16..23`, `WORLD0..255=256..511`). -/
theorem d3d9_transform_state_index_injective (s1 s2 : Nat) (slot : TransformSlot)
    (h1 : classifyTransformState s1 = some slot)
    (h2 : classifyTransformState s2 = some slot) :
    s1 = s2 := by
  have hInv : ∀ s sl, classifyTransformState s = some sl →
      match sl with
      | .view => s = 2
      | .projection => s = 3
      | .texture st => s = 16 + st
      | .world idx => s = 256 + idx := by
    intro s sl h
    unfold classifyTransformState at h
    split at h
    · rename_i h2'; injection h with hs; subst hs; exact beq_iff_eq.mp h2'
    · split at h
      · rename_i _ h3'; injection h with hs; subst hs; exact beq_iff_eq.mp h3'
      · split at h
        · rename_i _ _ hTex
          injection h with hs; subst hs
          simp only [Bool.and_eq_true, decide_eq_true_eq] at hTex
          omega
        · split at h
          · rename_i _ _ _ hWld
            injection h with hs; subst hs
            simp only [Bool.and_eq_true, decide_eq_true_eq] at hWld
            omega
          · contradiction
  have r1 := hInv s1 slot h1
  have r2 := hInv s2 slot h2
  cases slot <;> omega

end Dxmt9Semantics.TransformMatrix
