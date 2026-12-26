import Dxmt9Semantics.ApiConstants

/-!
# Metal 4 Mesh Shader Primitive Emulation Semantics (`D3DFILL_POINT`, `D3DRS_WRAP0..15`)

Formalizes:
1. Zero-overhead dispatch predicate `resolveMeshEmulationMode` ensuring normal
   draws (`fillMode ≠ D3DFILL_POINT`, `wrapActiveMask = 0`) and `POINTLIST`
   always stay on the fast Direct AIR + StageIn vertex pipeline.
2. Exact homogeneous clip-space projective triangle culling determinant
   `projectiveDet2D` and `cullTriangleProjective` matching `MTLWindingClockwise`.
3. Fixed-point shortest-arc cylindrical UV unwrapping `wrapCoordFixed`
   (congruence mod period, shortest-arc bound `[-k, k)`, and identity on short spans).
4. Exact primitive-to-vertex index expansion `primitiveVertexIndices` preserving
   D3D9 provoking-vertex ordering for strips and fans.
-/

namespace Dxmt9Semantics.MeshPrimitive

open Dxmt9Semantics.ApiConstants

inductive MeshEmulationMode where
  | none
  | fillPoint
  | cylindricalWrapTri
  | cylindricalWrapLine
  deriving DecidableEq, Repr, BEq, Inhabited

def resolveMeshEmulationMode (fillMode wrapActiveMask primType : Nat) : MeshEmulationMode :=
  if primType == 1 then
    .none
  else if fillMode == kD3DFILL_POINT && (primType == 4 || primType == 5 || primType == 6) then
    .fillPoint
  else if wrapActiveMask != 0 && (primType == 4 || primType == 5 || primType == 6) then
    .cylindricalWrapTri
  else if wrapActiveMask != 0 && (primType == 2 || primType == 3) then
    .cylindricalWrapLine
  else
    .none

theorem mesh_emulation_zero_overhead_normal (fillMode wrapActiveMask primType : Nat)
    (hFill : fillMode ≠ kD3DFILL_POINT) (hWrap : wrapActiveMask = 0) :
    resolveMeshEmulationMode fillMode wrapActiveMask primType = .none := by
  unfold resolveMeshEmulationMode
  subst hWrap
  have hne : (fillMode == kD3DFILL_POINT) = false := by
    simp [hFill]
  simp [hne]

theorem mesh_emulation_point_list_never_active (fillMode wrapActiveMask : Nat) :
    resolveMeshEmulationMode fillMode wrapActiveMask 1 = .none := by
  unfold resolveMeshEmulationMode
  simp

/-- Homogeneous 2D projective signed determinant `det([p0.xyw, p1.xyw, p2.xyw])`. -/
def projectiveDet2D (x0 y0 w0 x1 y1 w1 x2 y2 w2 : Int) : Int :=
  x0 * (y1 * w2 - w1 * y2) - y0 * (x1 * w2 - w1 * x2) + w0 * (x1 * y2 - y1 * x2)

/-- Projective culling matching Metal `MTLWindingClockwise` on `D3DCULL_*`.
    `cullMode = 2` (`D3DCULL_CW`) culls `det ≤ 0`; `cullMode = 3` (`D3DCULL_CCW`)
    culls `det ≥ 0`; `cullMode = 1` (`D3DCULL_NONE`) keeps all triangles. -/
def cullTriangleProjective (cullMode : Nat) (det : Int) : Bool :=
  if cullMode == 2 then det ≤ 0
  else if cullMode == 3 then det ≥ 0
  else false

theorem projective_det_scale_v0 (s x0 y0 w0 x1 y1 w1 x2 y2 w2 : Int) :
    projectiveDet2D (s * x0) (s * y0) (s * w0) x1 y1 w1 x2 y2 w2 =
      s * projectiveDet2D x0 y0 w0 x1 y1 w1 x2 y2 w2 := by
  unfold projectiveDet2D
  simp only [Int.mul_add, Int.mul_sub, Int.mul_assoc]

theorem projective_det_clip_v1 (a b x0 y0 w0 x1 y1 w1 x2 y2 w2 : Int) :
    projectiveDet2D x0 y0 w0 (a * x0 + b * x1) (a * y0 + b * y1) (a * w0 + b * w1) x2 y2 w2 =
      b * projectiveDet2D x0 y0 w0 x1 y1 w1 x2 y2 w2 := by
  unfold projectiveDet2D
  simp only [Int.mul_add, Int.mul_sub, Int.mul_comm, Int.mul_left_comm]
  omega

theorem cull_triangle_projective_modes :
    let detCw := projectiveDet2D (-1) 1 1 1 1 1 (-1) (-1) 1
    let detCcw := projectiveDet2D (-1) 1 1 (-1) (-1) 1 1 1 1
    detCw < 0 ∧
    detCcw > 0 ∧
    cullTriangleProjective 1 detCw = false ∧
    cullTriangleProjective 2 detCw = true ∧
    cullTriangleProjective 3 detCw = false ∧
    cullTriangleProjective 1 detCcw = false ∧
    cullTriangleProjective 2 detCcw = false ∧
    cullTriangleProjective 3 detCcw = true := by
  decide

/-- Fixed-point shortest-arc cylindrical coordinate unwrapping with period
    `2 * halfScale`, matching `val - floor((val - anchor) + 0.5)`. -/
def wrapCoordFixed (anchor val halfScale : Int) : Int :=
  if halfScale ≤ 0 then val
  else
    let period := 2 * halfScale
    let q := (val - anchor + halfScale) / period
    val - q * period

theorem wrap_coord_congruent_mod_one (a v k : Int) (hk : k > 0) :
    (wrapCoordFixed a v k - v) % (2 * k) = 0 := by
  unfold wrapCoordFixed
  have hnot : ¬(k ≤ 0) := by omega
  simp only [hnot, ↓reduceIte]
  have hsub : v - (v - a + k) / (2 * k) * (2 * k) - v =
      -((v - a + k) / (2 * k) * (2 * k)) := by omega
  rw [hsub]
  have hmul : -((v - a + k) / (2 * k) * (2 * k)) =
      (2 * k) * (-((v - a + k) / (2 * k))) := by
    simp [Int.mul_comm, Int.mul_neg]
  rw [hmul, Int.mul_emod_right]

theorem wrap_coord_shortest_arc (a v k : Int) (hk : k > 0) :
    -k ≤ wrapCoordFixed a v k - a ∧ wrapCoordFixed a v k - a < k := by
  unfold wrapCoordFixed
  have hnot : ¬(k ≤ 0) := by omega
  simp only [hnot, ↓reduceIte]
  have hp : 2 * k > 0 := by omega
  have hdiv := Int.mul_ediv_add_emod (v - a + k) (2 * k)
  have hlo := Int.emod_nonneg (v - a + k) (by omega : 2 * k ≠ 0)
  have hhi := Int.emod_lt_of_pos (v - a + k) hp
  have hcomm : (v - a + k) / (2 * k) * (2 * k) = (2 * k) * ((v - a + k) / (2 * k)) :=
    Int.mul_comm _ _
  omega

theorem wrap_coord_identity_when_short (a v k : Int) (hk : k > 0)
    (hlo : -k ≤ v - a) (hhi : v - a < k) :
    wrapCoordFixed a v k = v := by
  unfold wrapCoordFixed
  have hnot : ¬(k ≤ 0) := by omega
  simp only [hnot, ↓reduceIte]
  have hq : (v - a + k) / (2 * k) = 0 := Int.ediv_eq_zero_of_lt (by omega) (by omega)
  rw [hq]
  omega

/-- D3D9 primitive-to-vertex index triplet (lines use `.1` and `.2.1`).
    Matches D3D9 provoking-vertex order for TriangleStrip and TriangleFan. -/
def primitiveVertexIndices (primType primId : Nat) : Nat × Nat × Nat :=
  match primType with
  | 4 => (3 * primId, 3 * primId + 1, 3 * primId + 2)
  | 5 => if primId % 2 == 0 then (primId, primId + 1, primId + 2)
         else (primId, primId + 2, primId + 1)
  | 6 => (primId + 1, primId + 2, 0)
  | 2 => (2 * primId, 2 * primId + 1, 0)
  | 3 => (primId, primId + 1, 0)
  | _ => (0, 0, 0)

theorem primitive_vertex_indices_strip_fan_provoking (p : Nat) :
    (primitiveVertexIndices 5 p).1 = p ∧
    (primitiveVertexIndices 6 p).1 = p + 1 ∧
    (p % 2 = 1 → primitiveVertexIndices 5 p = (p, p + 2, p + 1)) ∧
    (p % 2 = 0 → primitiveVertexIndices 5 p = (p, p + 1, p + 2)) := by
  unfold primitiveVertexIndices
  refine ⟨?_, rfl, ?_, ?_⟩
  · by_cases h : p % 2 == 0 <;> simp [h]
  · intro hodd
    have hne : (p % 2 == 0) = false := by simp [hodd]
    simp [hne]
  · intro heven
    have heq : (p % 2 == 0) = true := by simp [heven]
    simp [heq]

end Dxmt9Semantics.MeshPrimitive
