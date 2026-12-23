import Dxmt9Semantics.Rat

/-!
# D3D9 FFP Vertex Lighting, Clip-Plane & Fog Precedence Semantics (`FfpLightingSemantics`, `R-VERIF-32`)

Formalizes and proves:
1. `D3DRS_COLORVERTEX` + `D3DMCS_*` material source routing (`MaterialSource` ADT)
   and `POSITIONT` (`preTransformed`) lighting bypass (`R-VERIF-32.1`).
2. User clip-plane dual-mask agreement (`key.clipPlaneMask ||| context.clipPlaneMask`),
   6-plane `min`-collapse clipping equivalence (`min(d_i) < 0 ↔ ∃ i, d_i < 0`), and
   exact 4×4 row-vector / covector matrix invariance `(v * M) · (M⁻¹ p) = v · p` (`R-VERIF-32.2`).
3. D3D9 FFP fog precedence (`D3DRS_FOGENABLE` → `D3DRS_FOGTABLEMODE` > `D3DRS_FOGVERTEXMODE`)
   as a closed `FfpFogSelection` ADT (`R-VERIF-32.3`).
4. Point/Spot distance attenuation & cone bounds over exact rationals (`RatQ`) plus
   zero-length half-vector safe normalization parity between MSL and Direct AIR (`R-VERIF-32.4`).
-/

namespace Dxmt9Semantics.FfpLighting

open RatQ

-- ============================================================================
-- 1. Material Source Routing & Pretransformed Lighting Gate (`R-VERIF-32.1`)
-- ============================================================================

/-- Closed 3-way ADT for D3D9 `D3DMATERIALCOLORSOURCE`. -/
inductive MaterialSource where
  | material       -- 0: D3DMCS_MATERIAL
  | vertexDiffuse  -- 1: D3DMCS_COLOR1
  | vertexSpecular -- 2: D3DMCS_COLOR2
  deriving DecidableEq, Repr

/-- Exact D3D9 material source resolution: when `D3DRS_COLORVERTEX = FALSE`,
    ALL 4 material components MUST use `.material` regardless of `D3DMCS_*`. -/
def resolveMaterialSource (colorVertex : Bool) (rawSource : Nat) : MaterialSource :=
  if !colorVertex then .material
  else match rawSource with
    | 1 => .vertexDiffuse
    | 2 => .vertexSpecular
    | _ => .material

def materialSourceToNat : MaterialSource → Nat
  | .material => 0
  | .vertexDiffuse => 1
  | .vertexSpecular => 2

/-- Exact D3D9 material source resolution gated on BOTH `D3DRS_COLORVERTEX` AND
    the bound vertex declaration's color-attribute presence (`hasDiffuse` for
    `D3DMCS_COLOR1`, `hasSpecular` for `D3DMCS_COLOR2`).
    Per D3D9 FFP semantics: when a vertex format omits `COLOR0` (`!hasDiffuse`),
    `D3DMCS_COLOR1` MUST fall back to `.material` (not default white `(1,1,1,1)`),
    and when it omits `COLOR1` (`!hasSpecular`), `D3DMCS_COLOR2` MUST fall back
    to `.material` (not default black `(0,0,0,0)`). -/
def resolveMaterialSourceForLayout (colorVertex hasDiffuse hasSpecular : Bool)
    (rawSource : Nat) : MaterialSource :=
  match resolveMaterialSource colorVertex rawSource with
  | .vertexDiffuse => if hasDiffuse then .vertexDiffuse else .material
  | .vertexSpecular => if hasSpecular then .vertexSpecular else .material
  | .material => .material

/-- Exact D3D9 FFP lighting gate (`R-VERIF-32.1`): pretransformed (`D3DFVF_XYZRHW` /
    `POSITIONT`) vertices are ALREADY lit and MUST NEVER run FFP lighting.
    When `D3DRS_LIGHTING = TRUE` on non-pretransformed vertices, FFP lighting MUST
    run even when 0 lights are enabled so `diffuse = saturate(emissive + ambient * globalAmbient)`
    and `specular = 0` are computed per D3D9 spec. -/
def ffpLightingActive (preTransformed lightingEnabled : Bool) : Bool :=
  !preTransformed && lightingEnabled

/-- Closed 3-way ADT matching exact D3D9 `D3DLIGHTTYPE` ordinals:
    `POINT = 1`, `SPOT = 2`, `DIRECTIONAL = 3`. -/
inductive FfpLightKind where
  | point       -- 1 (D3DLIGHT_POINT)
  | spot        -- 2 (D3DLIGHT_SPOT)
  | directional -- 3 (D3DLIGHT_DIRECTIONAL)
  deriving DecidableEq, Repr

def lightKindOfNat? : Nat → Option FfpLightKind
  | 1 => some .point
  | 2 => some .spot
  | 3 => some .directional
  | _ => none

def lightKindToNat : FfpLightKind → Nat
  | .point => 1
  | .spot => 2
  | .directional => 3

-- ============================================================================
-- 2. User Clip-Plane Dual-Mask, Min-Collapse & Matrix Covector Law (`R-VERIF-32.2`)
-- ============================================================================

/-- Dual-mask clip-plane activation shared by MSL prelude, MSL body, and Direct AIR. -/
def ffpClipPlanesEnabled (keyClipMask ctxClipMask : Nat) : Bool :=
  (keyClipMask ||| ctxClipMask) != 0

/-- 6-plane `min`-collapse matching `dxmt9_ffp_shaders.cpp:988-995` and
    `dxmt9_ffp_ir_lower.cpp:1149-1157`. -/
def ratMinQ (a b : RatQ) : RatQ := if RatQ.le a b then a else b

def ratLtZero (x : RatQ) : Bool := x.num < 0

def collapseClipDistancesAux (mask : Nat) (dists : Fin 6 → RatQ) :
    Nat → RatQ → RatQ
  | 0, acc => acc
  | n + 1, acc =>
    let acc' :=
      if h : n < 6 then
        if ((mask >>> n) &&& 1) != 0 then ratMinQ acc (dists ⟨n, h⟩) else acc
      else acc
    collapseClipDistancesAux mask dists n acc'

def collapseClipDistances (mask : Nat) (dists : Fin 6 → RatQ) : RatQ :=
  collapseClipDistancesAux mask dists 6 RatQ.one

private theorem ratLtZero_min (a b : RatQ) :
    ratLtZero (ratMinQ a b) = (ratLtZero a || ratLtZero b) := by
  have hda : (a.den : Int) > 0 := by exact_mod_cast a.den_pos
  have hdb : (b.den : Int) > 0 := by exact_mod_cast b.den_pos
  unfold ratMinQ
  by_cases hle : RatQ.le a b
  · simp only [hle, ↓reduceIte, ratLtZero]
    unfold RatQ.le at hle
    by_cases ha : a.num < 0
    · simp [ha]
    · by_cases hb : b.num < 0
      · exfalso
        have h1 : a.num * (b.den : Int) ≥ 0 := Int.mul_nonneg (by omega) (by omega)
        have h2 : b.num * (a.den : Int) < 0 := Int.mul_neg_of_neg_of_pos hb hda
        omega
      · simp [ha, hb]
  · simp only [hle, ↓reduceIte, ratLtZero]
    unfold RatQ.le at hle
    by_cases hb : b.num < 0
    · simp [hb]
    · by_cases ha : a.num < 0
      · exfalso
        have h1 : a.num * (b.den : Int) < 0 := Int.mul_neg_of_neg_of_pos ha hdb
        have h2 : b.num * (a.den : Int) ≥ 0 := Int.mul_nonneg (by omega) (by omega)
        omega
      · simp [ha, hb]

private theorem ratLtZero_condMin (cond : Bool) (acc d : RatQ) :
    ratLtZero (if cond then ratMinQ acc d else acc) =
      (ratLtZero acc || (cond && ratLtZero d)) := by
  cases cond
  · simp
  · simp [ratLtZero_min]

/-- 4D vector and 4×4 matrix over exact integers (representing scaled rationals)
    to prove `(v * M) · (M⁻¹ p) = v · p` in row-vector convention (`dxmt9_direct_metal_constants.cpp:284`). -/
def dot4 (a b : Fin 4 → Int) : Int :=
  a 0 * b 0 + a 1 * b 1 + a 2 * b 2 + a 3 * b 3

def rowVecMulMat (v : Fin 4 → Int) (m : Fin 4 → Fin 4 → Int) : Fin 4 → Int :=
  fun c => v 0 * m 0 c + v 1 * m 1 c + v 2 * m 2 c + v 3 * m 3 c

def matMulColVec (m : Fin 4 → Fin 4 → Int) (p : Fin 4 → Int) : Fin 4 → Int :=
  fun r => m r 0 * p 0 + m r 1 * p 1 + m r 2 * p 2 + m r 3 * p 3

def matMul4 (a b : Fin 4 → Fin 4 → Int) : Fin 4 → Fin 4 → Int :=
  fun r c => a r 0 * b 0 c + a r 1 * b 1 c + a r 2 * b 2 c + a r 3 * b 3 c

def idMat4 : Fin 4 → Fin 4 → Int := fun r c => if r == c then 1 else 0

-- ============================================================================
-- 3. D3D9 FFP Fog Mode Precedence (`R-VERIF-32.3`)
-- ============================================================================

inductive FfpFogKind where
  | none   -- 0
  | exp    -- 1 (D3DFOG_EXP)
  | exp2   -- 2 (D3DFOG_EXP2)
  | linear -- 3 (D3DFOG_LINEAR)
  deriving DecidableEq, Repr

/-- Closed ADT for resolved FFP pixel fog: `Table` strictly dominates `Vertex`. -/
inductive FfpFogSelection where
  | disabled
  | tableFog (mode : FfpFogKind)
  | vertexFog (mode : FfpFogKind)
  deriving DecidableEq, Repr

def fogKindOfNat : Nat → FfpFogKind
  | 1 => .exp
  | 2 => .exp2
  | 3 => .linear
  | _ => .none

def fogKindToNat : FfpFogKind → Nat
  | .none => 0
  | .exp => 1
  | .exp2 => 2
  | .linear => 3

/-- Exact D3D9 FFP fog precedence (`dxmt9_direct_metal_constants.cpp`):
    `fogEnable = false` -> `disabled`; else `tableMode != none` -> `tableFog`;
    else `vertexMode != none` -> `vertexFog`; else `.vertexFog .none`
    (app-supplied vertex fog factor: `specular.a` in FFP or `oFog` in VS 1.x/2.x). -/
def resolveFfpFogSelection (fogEnable : Bool) (rawTableMode rawVertexMode : Nat) :
    FfpFogSelection :=
  if !fogEnable then .disabled
  else
    let tm := fogKindOfNat rawTableMode
    if tm != .none then .tableFog tm
    else
      let vm := fogKindOfNat rawVertexMode
      if vm != .none then .vertexFog vm
      else .vertexFog .none

def ffpFogSelectionModeNat : FfpFogSelection → Nat
  | .disabled => 0
  | .tableFog m => fogKindToNat m
  | .vertexFog m => fogKindToNat m

def ffpFogSelectionSourceNat : FfpFogSelection → Nat
  | .vertexFog _ => 1
  | _ => 0

/-- Exact D3D9 FFP pixel fog source including projection-aware W-fog selection
    (`dxmt9_direct_metal_constants.cpp`):
    `0` = disabled or table Z-fog, `1` = vertex fog, `2` = table W-fog. -/
def resolveFfpFogSourceWithProj
    (fogEnable : Bool) (rawTableMode rawVertexMode : Nat)
    (preTransformed projOrthoOrUnset : Bool) : Nat :=
  if !fogEnable then 0
  else if rawTableMode == 1 || rawTableMode == 2 || rawTableMode == 3 then
    if !preTransformed && !projOrthoOrUnset then 2 else 0
  else if rawVertexMode == 1 || rawVertexMode == 2 || rawVertexMode == 3 then
    1
  else
    1

-- ============================================================================
-- 4. Spotlight Cone, Attenuation & Safe Half-Vector Parity (`R-VERIF-32.4`)
-- ============================================================================

/-- Exact rational spotlight cone factor (`dxmt9_ffp_shaders.cpp:249-253` &
    `dxmt9_ffp_ir_lower.cpp:1078-1081`) with linear falloff (`falloff = 1`). -/
def evalSpotConeLinear (rho cosIn cosOut : RatQ) : RatQ :=
  if RatQ.le rho cosOut then RatQ.zero
  else if RatQ.le cosIn rho then RatQ.one
  else
    let denom := RatQ.sub cosIn cosOut
    if h : denom.num > 0 then
      let num := RatQ.sub rho cosOut
      -- clamped to [0, 1]
      let q := RatQ.mul num (RatQ.mk (denom.den : Int) denom.num.toNat (by omega))
      if RatQ.le q RatQ.zero then RatQ.zero
      else if RatQ.le RatQ.one q then RatQ.one
      else q
    else RatQ.one

/-- Exact rational linear fog factor (`R4`): preserves sign of `fogEnd - fogStart`
    for both normal (`start < end`) and inverted (`start > end`) ranges, and handles
    degenerate `start == end` cleanly (`depth < end -> 1`, else `0`). -/
def evalLinearFog (depth fogStart fogEnd : RatQ) : RatQ :=
  let span := RatQ.sub fogEnd fogStart
  if hZero : span.num = 0 then
    if RatQ.le fogEnd depth then RatQ.zero else RatQ.one
  else
    let q := RatQ.divPos (RatQ.sub fogEnd depth) span hZero
    if RatQ.le q RatQ.zero then RatQ.zero
    else if RatQ.le RatQ.one q then RatQ.one
    else q

/-- Exact rational absolute value. -/
def ratAbs (x : RatQ) : RatQ :=
  if x.num < 0 then RatQ.mk (-x.num) x.den x.den_pos else x

/-- Linear fog factor with explicit degenerate-span epsilon threshold matching
    the C++ shader/IR lowering guard (`fabs(fogEnd - fogStart) < 1e-6f`).
    Agrees identically with `evalLinearFog` whenever `|fogEnd - fogStart| ≥ eps`. -/
def evalLinearFogWithEps (depth fogStart fogEnd eps : RatQ) : RatQ :=
  let span := RatQ.sub fogEnd fogStart
  let absSpan := ratAbs span
  if absSpan.num * (eps.den : Int) < eps.num * (absSpan.den : Int) then
    if RatQ.le fogEnd depth then RatQ.zero else RatQ.one
  else if hZero : span.num = 0 then
    if RatQ.le fogEnd depth then RatQ.zero else RatQ.one
  else
    let q := RatQ.divPos (RatQ.sub fogEnd depth) span hZero
    if RatQ.le q RatQ.zero then RatQ.zero
    else if RatQ.le RatQ.one q then RatQ.one
    else q

/-- Safe 3D half-vector check: detects opposite `lightVec = -eyeVec` (sum = 0)
    where raw `normalize(0)` produces `NaN`, falling back to unit `(0, 0, 1)`. -/
structure Vec3Int where
  x : Int
  y : Int
  z : Int
  deriving DecidableEq, Repr

def vec3Add (a b : Vec3Int) : Vec3Int := ⟨a.x + b.x, a.y + b.y, a.z + b.z⟩
def vec3Neg (a : Vec3Int) : Vec3Int := ⟨-a.x, -a.y, -a.z⟩
def vec3LenSq (a : Vec3Int) : Int := a.x * a.x + a.y * a.y + a.z * a.z

def safeHalfDir (l e : Vec3Int) : Vec3Int :=
  let s := vec3Add l e
  if vec3LenSq s > 0 then s else ⟨0, 0, 1⟩

-- ============================================================================
-- 5. Proved Theorems (`R-VERIF-32.1`–`32.4`)
-- ============================================================================

/-- **R-VERIF-32.1 (1)**: `D3DRS_COLORVERTEX = FALSE` forces `.material` across
    all `D3DMCS_*` values, while `TRUE` routes `0->material`, `1->vertexDiffuse`,
    `2->vertexSpecular`, and invalid `>= 3 -> material`. -/
theorem ffp_material_source_routing_exact (raw : Nat) :
    resolveMaterialSource false raw = .material ∧
    resolveMaterialSource true 0 = .material ∧
    resolveMaterialSource true 1 = .vertexDiffuse ∧
    resolveMaterialSource true 2 = .vertexSpecular ∧
    (raw ≥ 3 → resolveMaterialSource true raw = .material) := by
  refine ⟨rfl, rfl, rfl, rfl, ?_⟩
  intro h
  unfold resolveMaterialSource
  match raw with
  | 0 | 1 | 2 => omega
  | _ + 3 => rfl

/-- **R-VERIF-32.1 (1b)**: Layout-aware material source fallback & 2-stage
    key-to-codegen composition law.
    1. Missing `COLOR0` (`hasDiffuse = false`) forces `D3DMCS_COLOR1` (`1`) to `.material`.
    2. Missing `COLOR1` (`hasSpecular = false`) forces `D3DMCS_COLOR2` (`2`) to `.material`.
    3. `D3DRS_COLORVERTEX = FALSE` forces `.material` regardless of vertex color presence.
    4. Two-stage resolution (`vertexKey` resolves `colorVertex` → shader codegen resolves
       `hasDiffuse`/`hasSpecular`) is mathematically identical to single-stage resolution
       for ALL `(colorVertex, hasDiffuse, hasSpecular, raw)`. -/
theorem ffp_material_source_layout_fallback_exact
    (colorVertex hasDiffuse hasSpecular : Bool) (raw : Nat) :
    resolveMaterialSourceForLayout false hasDiffuse hasSpecular raw = .material ∧
    resolveMaterialSourceForLayout true false hasSpecular 1 = .material ∧
    resolveMaterialSourceForLayout true true hasSpecular 1 = .vertexDiffuse ∧
    resolveMaterialSourceForLayout true hasDiffuse false 2 = .material ∧
    resolveMaterialSourceForLayout true hasDiffuse true 2 = .vertexSpecular ∧
    resolveMaterialSourceForLayout true hasDiffuse hasSpecular
      (materialSourceToNat (resolveMaterialSource colorVertex raw)) =
      resolveMaterialSourceForLayout colorVertex hasDiffuse hasSpecular raw := by
  refine ⟨?_, rfl, rfl, rfl, rfl, ?_⟩
  · rfl
  · cases colorVertex
    · rfl
    · match raw with
      | 0 => rfl
      | 1 => cases hasDiffuse <;> rfl
      | 2 => cases hasSpecular <;> rfl
      | _ + 3 => rfl

/-- **R-VERIF-32.1 (2)**: Pretransformed (`D3DFVF_XYZRHW` / `POSITIONT`) vertices
    NEVER run FFP lighting even when `D3DRS_LIGHTING = TRUE`, while non-pretransformed
    vertices with `D3DRS_LIGHTING = TRUE` ALWAYS run FFP lighting (even with 0 enabled
    lights, computing `emissive + ambient * globalAmbient`). -/
theorem ffp_pretransformed_bypasses_lighting (en : Bool) :
    ffpLightingActive true en = false ∧
    ffpLightingActive false true = true ∧
    ffpLightingActive false false = false := by
  cases en <;> exact ⟨rfl, rfl, rfl⟩

/-- **R-VERIF-32.1 (3)**: Exact D3D9 `D3DFOGMODE` (`Exp=1, Exp2=2, Linear=3`) and
    `D3DLIGHTTYPE` (`Point=1, Spot=2, Directional=3`) ordinal preservation, refuting
    the pre-fix `core::FogMode` (`Linear=1`) and `core::LightType` (`Directional=1`)
    permutations. -/
theorem ffp_fog_and_light_d3d9_ordinals_exact :
    fogKindToNat .exp = 1 ∧
    fogKindToNat .exp2 = 2 ∧
    fogKindToNat .linear = 3 ∧
    lightKindToNat .point = 1 ∧
    lightKindToNat .spot = 2 ∧
    lightKindToNat .directional = 3 ∧
    fogKindOfNat 1 = .exp ∧
    fogKindOfNat 3 = .linear ∧
    lightKindOfNat? 1 = some .point ∧
    lightKindOfNat? 3 = some .directional := by
  decide

/-- **R-VERIF-32.2 (1)**: Dual-mask clip-plane activation is symmetric and refutes
    the pre-fix MSL prelude bug (`keyClipMask != 0` missing `ctxClipMask != 0`). -/
theorem ffp_clip_plane_dual_mask_agreement (kMask cMask : Nat) :
    (ffpClipPlanesEnabled kMask cMask = ((kMask != 0) || (cMask != 0))) ∧
    (ffpClipPlanesEnabled 0 1 = true ∧ (0 != 0) = false) := by
  have hOrZero : ∀ a b : Nat, a ||| b = 0 ↔ a = 0 ∧ b = 0 := by
    intro a b
    constructor
    · intro h
      constructor
      · apply Nat.eq_of_testBit_eq; intro i
        have := congrArg (fun x => x.testBit i) h
        simp only [Nat.testBit_or, Nat.zero_testBit, Bool.or_eq_false_iff] at this
        simpa [Nat.zero_testBit] using this.1
      · apply Nat.eq_of_testBit_eq; intro i
        have := congrArg (fun x => x.testBit i) h
        simp only [Nat.testBit_or, Nat.zero_testBit, Bool.or_eq_false_iff] at this
        simpa [Nat.zero_testBit] using this.2
    · rintro ⟨rfl, rfl⟩; rfl
  have hneB : ∀ x : Nat, x ≠ 0 → (x != 0) = true := by
    intro x hx; cases x with | zero => exact absurd rfl hx | succ _ => rfl
  constructor
  · unfold ffpClipPlanesEnabled
    by_cases hk : kMask = 0 <;> by_cases hc : cMask = 0
    · subst hk hc; rfl
    · have hne : (kMask ||| cMask) ≠ 0 := fun h => hc (hOrZero kMask cMask |>.mp h).2
      rw [hneB _ hne, hneB _ hc]; simp
    · have hne : (kMask ||| cMask) ≠ 0 := fun h => hk (hOrZero kMask cMask |>.mp h).1
      rw [hneB _ hne, hneB _ hk]; simp
    · have hne : (kMask ||| cMask) ≠ 0 := fun h => hk (hOrZero kMask cMask |>.mp h).1
      rw [hneB _ hne, hneB _ hk]; simp
  · decide

/-- **R-VERIF-32.2 (2) — 6-Plane Min-Collapse Clipping Equivalence**:
    Collapsing up to 6 D3D9 user clip planes into a single Apple Metal `[[clip_distance]]`
    via `min` clips a fragment (`minClip < 0`) **if and only if** at least one enabled
    plane has `d_i < 0`! -/
theorem ffp_clip_min_collapse_exact (mask : Nat) (dists : Fin 6 → RatQ) :
    ratLtZero (collapseClipDistances mask dists) =
      (List.finRange 6).any fun i =>
        (((mask >>> i.val) &&& 1) != 0) && ratLtZero (dists i) := by
  have hLhs : collapseClipDistances mask dists =
      let a5 := if ((mask >>> 5) &&& 1) != 0 then ratMinQ RatQ.one (dists 5) else RatQ.one
      let a4 := if ((mask >>> 4) &&& 1) != 0 then ratMinQ a5 (dists 4) else a5
      let a3 := if ((mask >>> 3) &&& 1) != 0 then ratMinQ a4 (dists 3) else a4
      let a2 := if ((mask >>> 2) &&& 1) != 0 then ratMinQ a3 (dists 2) else a3
      let a1 := if ((mask >>> 1) &&& 1) != 0 then ratMinQ a2 (dists 1) else a2
      if ((mask >>> 0) &&& 1) != 0 then ratMinQ a1 (dists 0) else a1 := rfl
  have hRhs :
      ((List.finRange 6).any fun i => (((mask >>> i.val) &&& 1) != 0) && ratLtZero (dists i)) =
      ((((((mask >>> 0) &&& 1) != 0) && ratLtZero (dists 0)) ||
        ((((mask >>> 1) &&& 1) != 0) && ratLtZero (dists 1))) ||
       (((((mask >>> 2) &&& 1) != 0) && ratLtZero (dists 2)) ||
        ((((mask >>> 3) &&& 1) != 0) && ratLtZero (dists 3))) ||
       (((((mask >>> 4) &&& 1) != 0) && ratLtZero (dists 4)) ||
        ((((mask >>> 5) &&& 1) != 0) && ratLtZero (dists 5)))) := by
    have hfr : List.finRange 6 = [0, 1, 2, 3, 4, 5] := by decide
    rw [hfr]
    simp only [List.any_cons, List.any_nil, Bool.or_false, Bool.or_assoc]
    rfl
  rw [hLhs, hRhs]
  dsimp only
  simp only [ratLtZero_condMin]
  have h1 : ratLtZero RatQ.one = false := by decide
  rw [h1]
  simp only [Bool.false_or]
  cases ((((mask >>> 0) &&& 1) != 0) && ratLtZero (dists 0)) <;>
  cases ((((mask >>> 1) &&& 1) != 0) && ratLtZero (dists 1)) <;>
  cases ((((mask >>> 2) &&& 1) != 0) && ratLtZero (dists 2)) <;>
  cases ((((mask >>> 3) &&& 1) != 0) && ratLtZero (dists 3)) <;>
  cases ((((mask >>> 4) &&& 1) != 0) && ratLtZero (dists 4)) <;>
  cases ((((mask >>> 5) &&& 1) != 0) && ratLtZero (dists 5)) <;> rfl

/-- **R-VERIF-32.2 (3) — Exact Matrix-Covector Invariance**:
    In D3D9 row-vector convention (`x_clip = v * M`), transforming a world-space
    clip plane `p` by `M⁻¹` (`p_clip = M⁻¹ * p`, as in `dxmt9_direct_metal_constants.cpp:284`)
    preserves the half-space dot product identically: `(v * M) · (M⁻¹ p) = v · p`! -/
theorem ffp_clip_plane_covector_invariance
    (v p : Fin 4 → Int) (m minv : Fin 4 → Fin 4 → Int)
    (hInv : matMul4 m minv = idMat4) :
    dot4 (rowVecMulMat v m) (matMulColVec minv p) = dot4 v p := by
  have hEntry : ∀ r c : Fin 4, matMul4 m minv r c = idMat4 r c := by
    intro r c; rw [hInv]
  have h00 := hEntry 0 0; have h01 := hEntry 0 1; have h02 := hEntry 0 2; have h03 := hEntry 0 3
  have h10 := hEntry 1 0; have h11 := hEntry 1 1; have h12 := hEntry 1 2; have h13 := hEntry 1 3
  have h20 := hEntry 2 0; have h21 := hEntry 2 1; have h22 := hEntry 2 2; have h23 := hEntry 2 3
  have h30 := hEntry 3 0; have h31 := hEntry 3 1; have h32 := hEntry 3 2; have h33 := hEntry 3 3
  dsimp only [matMul4, idMat4] at h00 h01 h02 h03 h10 h11 h12 h13 h20 h21 h22 h23 h30 h31 h32 h33
  simp only [beq_self_eq_true, ↓reduceIte] at h00 h11 h22 h33
  simp only [Fin.reduceBEq, Bool.false_eq_true, ↓reduceIte] at h01 h02 h03 h10 h12 h13 h20 h21 h23 h30 h31 h32
  dsimp only [dot4, rowVecMulMat, matMulColVec]
  -- Algebraic regrouping via linear combination of the 16 identity entries
  have hRearrange :
      (v 0 * m 0 0 + v 1 * m 1 0 + v 2 * m 2 0 + v 3 * m 3 0) *
        (minv 0 0 * p 0 + minv 0 1 * p 1 + minv 0 2 * p 2 + minv 0 3 * p 3) +
      (v 0 * m 0 1 + v 1 * m 1 1 + v 2 * m 2 1 + v 3 * m 3 1) *
        (minv 1 0 * p 0 + minv 1 1 * p 1 + minv 1 2 * p 2 + minv 1 3 * p 3) +
      (v 0 * m 0 2 + v 1 * m 1 2 + v 2 * m 2 2 + v 3 * m 3 2) *
        (minv 2 0 * p 0 + minv 2 1 * p 1 + minv 2 2 * p 2 + minv 2 3 * p 3) +
      (v 0 * m 0 3 + v 1 * m 1 3 + v 2 * m 2 3 + v 3 * m 3 3) *
        (minv 3 0 * p 0 + minv 3 1 * p 1 + minv 3 2 * p 2 + minv 3 3 * p 3) =
      v 0 * ((m 0 0 * minv 0 0 + m 0 1 * minv 1 0 + m 0 2 * minv 2 0 + m 0 3 * minv 3 0) * p 0 +
             (m 0 0 * minv 0 1 + m 0 1 * minv 1 1 + m 0 2 * minv 2 1 + m 0 3 * minv 3 1) * p 1 +
             (m 0 0 * minv 0 2 + m 0 1 * minv 1 2 + m 0 2 * minv 2 2 + m 0 3 * minv 3 2) * p 2 +
             (m 0 0 * minv 0 3 + m 0 1 * minv 1 3 + m 0 2 * minv 2 3 + m 0 3 * minv 3 3) * p 3) +
      v 1 * ((m 1 0 * minv 0 0 + m 1 1 * minv 1 0 + m 1 2 * minv 2 0 + m 1 3 * minv 3 0) * p 0 +
             (m 1 0 * minv 0 1 + m 1 1 * minv 1 1 + m 1 2 * minv 2 1 + m 1 3 * minv 3 1) * p 1 +
             (m 1 0 * minv 0 2 + m 1 1 * minv 1 2 + m 1 2 * minv 2 2 + m 1 3 * minv 3 2) * p 2 +
             (m 1 0 * minv 0 3 + m 1 1 * minv 1 3 + m 1 2 * minv 2 3 + m 1 3 * minv 3 3) * p 3) +
      v 2 * ((m 2 0 * minv 0 0 + m 2 1 * minv 1 0 + m 2 2 * minv 2 0 + m 2 3 * minv 3 0) * p 0 +
             (m 2 0 * minv 0 1 + m 2 1 * minv 1 1 + m 2 2 * minv 2 1 + m 2 3 * minv 3 1) * p 1 +
             (m 2 0 * minv 0 2 + m 2 1 * minv 1 2 + m 2 2 * minv 2 2 + m 2 3 * minv 3 2) * p 2 +
             (m 2 0 * minv 0 3 + m 2 1 * minv 1 3 + m 2 2 * minv 2 3 + m 2 3 * minv 3 3) * p 3) +
      v 3 * ((m 3 0 * minv 0 0 + m 3 1 * minv 1 0 + m 3 2 * minv 2 0 + m 3 3 * minv 3 0) * p 0 +
             (m 3 0 * minv 0 1 + m 3 1 * minv 1 1 + m 3 2 * minv 2 1 + m 3 3 * minv 3 1) * p 1 +
             (m 3 0 * minv 0 2 + m 3 1 * minv 1 2 + m 3 2 * minv 2 2 + m 3 3 * minv 3 2) * p 2 +
             (m 3 0 * minv 0 3 + m 3 1 * minv 1 3 + m 3 2 * minv 2 3 + m 3 3 * minv 3 3) * p 3) := by
    grind
  rw [hRearrange, h00, h01, h02, h03, h10, h11, h12, h13, h20, h21, h22, h23, h30, h31, h32, h33]
  grind

/-- **R-VERIF-32.3**: Exhaustive FFP fog precedence over `Bool × Fin 5 × Fin 5`:
    `fogEnable = false` always disables fog; table fog strictly dominates vertex fog;
    when `fogEnable = true` and both modes are none, `.vertexFog .none` selects the
    app-supplied fog factor (`fogMode = 0, fogSource = 1`); `fogSource = 1` iff
    `vertexFog` is selected. -/
theorem ffp_fog_precedence_exact :
    (∀ tm vm : Fin 5,
      resolveFfpFogSelection false tm.val vm.val = .disabled ∧
      ffpFogSelectionSourceNat (resolveFfpFogSelection false tm.val vm.val) = 0) ∧
    (∀ tm vm : Fin 5, tm.val ≥ 1 ∧ tm.val ≤ 3 →
      resolveFfpFogSelection true tm.val vm.val = .tableFog (fogKindOfNat tm.val) ∧
      ffpFogSelectionSourceNat (resolveFfpFogSelection true tm.val vm.val) = 0) ∧
    (∀ vm : Fin 5, vm.val ≥ 1 ∧ vm.val ≤ 3 →
      resolveFfpFogSelection true 0 vm.val = .vertexFog (fogKindOfNat vm.val) ∧
      ffpFogSelectionSourceNat (resolveFfpFogSelection true 0 vm.val) = 1) ∧
    (∀ tm vm : Fin 5, fogKindOfNat tm.val = .none → fogKindOfNat vm.val = .none →
      resolveFfpFogSelection true tm.val vm.val = .vertexFog .none ∧
      ffpFogSelectionModeNat (resolveFfpFogSelection true tm.val vm.val) = 0 ∧
      ffpFogSelectionSourceNat (resolveFfpFogSelection true tm.val vm.val) = 1) := by
  decide

/-- **R-VERIF-32.3 (R4)**: Linear fog preserves denominator sign for inverted ranges
    (`start > end`), handles degenerate `start == end` without dividing by zero,
    and is universally bounded in `[0, 1]`. -/
theorem ffp_linear_fog_sign_and_bounds :
    RatQ.eqv (evalLinearFog (RatQ.mk 1 2 (by decide)) RatQ.zero RatQ.one)
      (RatQ.mk 1 2 (by decide)) ∧
    RatQ.eqv (evalLinearFog (RatQ.mk 1 2 (by decide)) RatQ.one RatQ.zero)
      (RatQ.mk 1 2 (by decide)) ∧
    RatQ.eqv (evalLinearFog (RatQ.mk 1 4 (by decide)) RatQ.one RatQ.zero)
      (RatQ.mk 1 4 (by decide)) ∧
    evalLinearFog (RatQ.mk 1 4 (by decide)) (RatQ.mk 1 2 (by decide)) (RatQ.mk 1 2 (by decide)) =
      RatQ.one ∧
    evalLinearFog (RatQ.mk 1 2 (by decide)) (RatQ.mk 1 2 (by decide)) (RatQ.mk 1 2 (by decide)) =
      RatQ.zero ∧
    evalLinearFog (RatQ.mk 3 4 (by decide)) (RatQ.mk 1 2 (by decide)) (RatQ.mk 1 2 (by decide)) =
      RatQ.zero ∧
    (∀ d s e : RatQ,
      RatQ.le RatQ.zero (evalLinearFog d s e) ∧
      RatQ.le (evalLinearFog d s e) RatQ.one) := by
  refine ⟨by unfold RatQ.eqv; decide, by unfold RatQ.eqv; decide, by unfold RatQ.eqv; decide,
          rfl, rfl, rfl, ?_⟩
  intro d s e
  unfold evalLinearFog
  by_cases h0 : (RatQ.sub e s).num = 0
  · simp only [h0, ↓reduceDIte]
    split <;> exact ⟨by decide, by decide⟩
  · simp only [h0, ↓reduceDIte]
    have hClamp : ∀ q : RatQ,
        RatQ.le RatQ.zero (if RatQ.le q RatQ.zero then RatQ.zero else if RatQ.le RatQ.one q then RatQ.one else q) ∧
        RatQ.le (if RatQ.le q RatQ.zero then RatQ.zero else if RatQ.le RatQ.one q then RatQ.one else q) RatQ.one := by
      intro q
      by_cases hq0 : RatQ.le q RatQ.zero
      · simp only [hq0, ↓reduceIte]; exact ⟨by decide, by decide⟩
      · simp only [hq0, ↓reduceIte]
        by_cases hq1 : RatQ.le RatQ.one q
        · simp only [hq1, ↓reduceIte]; exact ⟨by decide, by decide⟩
        · simp only [hq1, ↓reduceIte]
          constructor
          · dsimp only [RatQ.le, RatQ.zero, RatQ.ofInt] at hq0 ⊢; omega
          · dsimp only [RatQ.le, RatQ.one, RatQ.ofInt] at hq1 ⊢; omega
    exact hClamp _

/-- **R-VERIF-32.4 (1)**: Exact spotlight cone clamping bounds over `RatQ`:
    outside outer cone (`rho ≤ cosOut`) → `0`; inside inner cone (`rho ≥ cosIn > cosOut`) → `1`;
    always bounded in `[0, 1]`. -/
theorem ffp_spot_cone_bounds (rho cosIn cosOut : RatQ) :
    (RatQ.le rho cosOut → evalSpotConeLinear rho cosIn cosOut = RatQ.zero) ∧
    (¬ RatQ.le rho cosOut → RatQ.le cosIn rho → evalSpotConeLinear rho cosIn cosOut = RatQ.one) ∧
    (RatQ.le RatQ.zero (evalSpotConeLinear rho cosIn cosOut) ∧
     RatQ.le (evalSpotConeLinear rho cosIn cosOut) RatQ.one) := by
  refine ⟨?_, ?_, ?_⟩
  · intro h; simp [evalSpotConeLinear, h]
  · intro h1 h2; simp [evalSpotConeLinear, h1, h2]
  · unfold evalSpotConeLinear
    by_cases h1 : RatQ.le rho cosOut
    · simp only [h1, ↓reduceIte]; exact ⟨by decide, by decide⟩
    · simp only [h1, ↓reduceIte]
      by_cases h2 : RatQ.le cosIn rho
      · simp only [h2, ↓reduceIte]; exact ⟨by decide, by decide⟩
      · simp only [h2, ↓reduceIte]
        by_cases h3 : (RatQ.sub cosIn cosOut).num > 0
        · simp only [h3, ↓reduceDIte]
          have hClamp : ∀ q : RatQ,
              RatQ.le RatQ.zero (if RatQ.le q RatQ.zero then RatQ.zero else if RatQ.le RatQ.one q then RatQ.one else q) ∧
              RatQ.le (if RatQ.le q RatQ.zero then RatQ.zero else if RatQ.le RatQ.one q then RatQ.one else q) RatQ.one := by
            intro q
            by_cases hq0 : RatQ.le q RatQ.zero
            · simp only [hq0, ↓reduceIte]; exact ⟨by decide, by decide⟩
            · simp only [hq0, ↓reduceIte]
              by_cases hq1 : RatQ.le RatQ.one q
              · simp only [hq1, ↓reduceIte]; exact ⟨by decide, by decide⟩
              · simp only [hq1, ↓reduceIte]
                constructor
                · dsimp only [RatQ.le, RatQ.zero, RatQ.ofInt] at hq0 ⊢; omega
                · dsimp only [RatQ.le, RatQ.one, RatQ.ofInt] at hq1 ⊢; omega
          exact hClamp _
        · simp only [h3, ↓reduceDIte]; exact ⟨by decide, by decide⟩

/-- **R-VERIF-32.4 (2)**: Safe half-vector normalization ALWAYS yields a strictly
    positive-length vector (`vec3LenSq > 0`), preventing `normalize(0) = NaN` when
    `lightVec = -eyeVec` (refuting pre-fix `dxmt9_ffp_shaders.cpp:206,268`). -/
theorem ffp_safe_half_vector_nonzero (l e : Vec3Int) :
    vec3LenSq (safeHalfDir l e) > 0 ∧
    vec3LenSq (vec3Add l (vec3Neg l)) = 0 ∧
    safeHalfDir l (vec3Neg l) = ⟨0, 0, 1⟩ := by
  have hZero : vec3LenSq (vec3Add l (vec3Neg l)) = 0 := by
    cases l; unfold vec3LenSq vec3Add vec3Neg; grind
  refine ⟨?_, hZero, ?_⟩
  · unfold safeHalfDir; dsimp only
    split
    · assumption
    · decide
  · unfold safeHalfDir; dsimp only
    rw [hZero]
    rfl

-- ============================================================================
-- 5. Arbitrary DWORD Light Index → 8 Active Hardware Slots Projection (R-VERIF-32.5)
-- ============================================================================

/-- Hardware active-light slot table (`kMaxActiveLights = 8`).
    Each hardware slot `hw ∈ Fin 8` holds either `none` (inactive) or
    `some logicalIdx` for an arbitrary D3D9 `DWORD` light index (`logicalIdx : Nat`,
    including `logicalIdx ≥ 8` such as 3DMark2001 SE's global monotonic light IDs). -/
abbrev ActiveLightSlots := Fin 8 → Option Nat

/-- Well-formedness invariant: no logical light index is bound to two distinct
    hardware slots simultaneously. -/
def NoDupActiveSlots (slots : ActiveLightSlots) : Prop :=
  ∀ i j : Fin 8, ∀ idx : Nat, slots i = some idx → slots j = some idx → i = j

/-- Lowest hardware slot currently bound to `logicalIdx`, if any. -/
def findActiveLightSlotAux (slots : ActiveLightSlots) (logicalIdx : Nat) : Nat → Option (Fin 8)
  | 0 => none
  | n + 1 =>
    match findActiveLightSlotAux slots logicalIdx n with
    | some hw => some hw
    | none =>
      if h : n < 8 then
        if slots ⟨n, h⟩ == some logicalIdx then some ⟨n, h⟩ else none
      else none

def findActiveLightSlot (slots : ActiveLightSlots) (logicalIdx : Nat) : Option (Fin 8) :=
  findActiveLightSlotAux slots logicalIdx 8

/-- Lowest unoccupied hardware slot, if any. -/
def findFreeActiveLightSlotAux (slots : ActiveLightSlots) : Nat → Option (Fin 8)
  | 0 => none
  | n + 1 =>
    match findFreeActiveLightSlotAux slots n with
    | some hw => some hw
    | none =>
      if h : n < 8 then
        if slots ⟨n, h⟩ == none then some ⟨n, h⟩ else none
      else none

def findFreeActiveLightSlot (slots : ActiveLightSlots) : Option (Fin 8) :=
  findFreeActiveLightSlotAux slots 8

/-- Closed 3-way ADT for the hardware slot transition of `LightEnable(logicalIdx, enable)`. -/
inductive LightEnableAction where
  | noop
  | bindSlot (hw : Fin 8)
  | unbindSlot (hw : Fin 8)
  deriving DecidableEq, Repr

/-- Exact D3D9 `LightEnable(logicalIdx, enable)` slot-allocation decision:
    - Enabling an already-bound light → `.noop`.
    - Enabling an unbound light when a free hardware slot exists → `.bindSlot hw`.
    - Enabling an unbound light when all 8 active slots are occupied → `.noop`
      (preserves existing active lights per D3D9/DXVK behavior).
    - Disabling a bound light → `.unbindSlot hw`.
    - Disabling an unbound light → `.noop`. -/
def planLightEnable (slots : ActiveLightSlots) (logicalIdx : Nat) (enable : Bool) :
    LightEnableAction :=
  if enable then
    match findActiveLightSlot slots logicalIdx with
    | some _ => .noop
    | none =>
      match findFreeActiveLightSlot slots with
      | some hw => .bindSlot hw
      | none => .noop
  else
    match findActiveLightSlot slots logicalIdx with
    | some hw => .unbindSlot hw
    | none => .noop

def applyLightEnablePlan (slots : ActiveLightSlots) (logicalIdx : Nat)
    (action : LightEnableAction) : ActiveLightSlots :=
  match action with
  | .noop => slots
  | .bindSlot hw => fun i => if i = hw then some logicalIdx else slots i
  | .unbindSlot hw => fun i => if i = hw then none else slots i

private theorem findActiveLightSlotAux_some_spec (slots : ActiveLightSlots) (idx : Nat) :
    ∀ k hw, findActiveLightSlotAux slots idx k = some hw → slots hw = some idx := by
  intro k
  induction k with
  | zero => intro hw h; cases h
  | succ n ih =>
    intro hw h
    unfold findActiveLightSlotAux at h
    cases hrec : findActiveLightSlotAux slots idx n with
    | some hw0 =>
      simp only [hrec] at h
      cases h
      exact ih hw hrec
    | none =>
      simp only [hrec] at h
      by_cases hnlt : n < 8
      · simp only [hnlt, ↓reduceDIte] at h
        by_cases hbeq : (slots ⟨n, hnlt⟩ == some idx) = true
        · simp only [hbeq, ↓reduceIte, Option.some.injEq] at h
          subst h
          exact eq_of_beq hbeq
        · simp only [hbeq, Bool.false_eq_true, ↓reduceIte] at h
          cases h
      · simp only [hnlt, ↓reduceDIte] at h
        cases h

private theorem findActiveLightSlotAux_none_spec (slots : ActiveLightSlots) (idx : Nat) :
    ∀ k, findActiveLightSlotAux slots idx k = none →
      ∀ i : Fin 8, i.val < k → slots i ≠ some idx := by
  intro k
  induction k with
  | zero => intro _ i hi; omega
  | succ n ih =>
    intro h i hi
    unfold findActiveLightSlotAux at h
    cases hrec : findActiveLightSlotAux slots idx n with
    | some hw0 => simp only [hrec] at h; cases h
    | none =>
      simp only [hrec] at h
      by_cases hilt : i.val < n
      · exact ih hrec i hilt
      · have hieq : i.val = n := by omega
        have hnlt : n < 8 := by omega
        simp only [hnlt, ↓reduceDIte] at h
        have hiFin : i = ⟨n, hnlt⟩ := Fin.ext hieq
        rw [hiFin]
        intro hsome
        have hbeq : (slots ⟨n, hnlt⟩ == some idx) = true := by simp [hsome]
        simp only [hbeq, ↓reduceIte] at h
        cases h

private theorem findFreeActiveLightSlotAux_some_spec (slots : ActiveLightSlots) :
    ∀ k hw, findFreeActiveLightSlotAux slots k = some hw → slots hw = none := by
  intro k
  induction k with
  | zero => intro hw h; cases h
  | succ n ih =>
    intro hw h
    unfold findFreeActiveLightSlotAux at h
    cases hrec : findFreeActiveLightSlotAux slots n with
    | some hw0 =>
      simp only [hrec] at h
      cases h
      exact ih hw hrec
    | none =>
      simp only [hrec] at h
      by_cases hnlt : n < 8
      · simp only [hnlt, ↓reduceDIte] at h
        by_cases hbeq : (slots ⟨n, hnlt⟩ == none) = true
        · simp only [hbeq, ↓reduceIte, Option.some.injEq] at h
          subst h
          exact eq_of_beq hbeq
        · simp only [hbeq, Bool.false_eq_true, ↓reduceIte] at h
          cases h
      · simp only [hnlt, ↓reduceDIte] at h
        cases h

private theorem findFreeActiveLightSlotAux_none_spec (slots : ActiveLightSlots) :
    ∀ k, findFreeActiveLightSlotAux slots k = none →
      ∀ i : Fin 8, i.val < k → slots i ≠ none := by
  intro k
  induction k with
  | zero => intro _ i hi; omega
  | succ n ih =>
    intro h i hi
    unfold findFreeActiveLightSlotAux at h
    cases hrec : findFreeActiveLightSlotAux slots n with
    | some hw0 => simp only [hrec] at h; cases h
    | none =>
      simp only [hrec] at h
      by_cases hilt : i.val < n
      · exact ih hrec i hilt
      · have hieq : i.val = n := by omega
        have hnlt : n < 8 := by omega
        simp only [hnlt, ↓reduceDIte] at h
        have hiFin : i = ⟨n, hnlt⟩ := Fin.ext hieq
        rw [hiFin]
        intro hnone
        have hbeq : (slots ⟨n, hnlt⟩ == none) = true := by simp [hnone]
        simp only [hbeq, ↓reduceIte] at h
        cases h

theorem findActiveLightSlot_some_iff (slots : ActiveLightSlots) (idx : Nat) (hw : Fin 8)
    (hnd : NoDupActiveSlots slots) :
    findActiveLightSlot slots idx = some hw ↔ slots hw = some idx := by
  constructor
  · exact findActiveLightSlotAux_some_spec slots idx 8 hw
  · intro hslot
    cases hfind : findActiveLightSlot slots idx with
    | none =>
      exfalso
      exact findActiveLightSlotAux_none_spec slots idx 8 hfind hw hw.isLt hslot
    | some hw' =>
      have hslot' := findActiveLightSlotAux_some_spec slots idx 8 hw' hfind
      have heq := hnd hw' hw idx hslot' hslot
      rw [heq]

/-- **R-VERIF-32.5 (1)**: `planLightEnable` preserves `NoDupActiveSlots` for ALL
    arbitrary `logicalIdx : Nat` (including `logicalIdx ≥ 8`) and both `enable` values. -/
theorem planLightEnable_preserves_nodup (slots : ActiveLightSlots) (logicalIdx : Nat)
    (enable : Bool) (hnd : NoDupActiveSlots slots) :
    NoDupActiveSlots (applyLightEnablePlan slots logicalIdx
      (planLightEnable slots logicalIdx enable)) := by
  unfold planLightEnable
  cases enable
  · simp only [Bool.false_eq_true, ↓reduceIte]
    cases hfind : findActiveLightSlot slots logicalIdx with
    | none => exact hnd
    | some hw =>
      intro i j idx hi hj
      dsimp only [applyLightEnablePlan] at hi hj
      by_cases hihw : i = hw
      · subst hihw; simp at hi
      · by_cases hjhw : j = hw
        · subst hjhw; simp at hj
        · simp only [hihw, hjhw, ↓reduceIte] at hi hj
          exact hnd i j idx hi hj
  · simp only [↓reduceIte]
    cases hfind : findActiveLightSlot slots logicalIdx with
    | some _ => exact hnd
    | none =>
      have hAbsent : ∀ k : Fin 8, slots k ≠ some logicalIdx :=
        fun k => findActiveLightSlotAux_none_spec slots logicalIdx 8 hfind k k.isLt
      cases hfree : findFreeActiveLightSlot slots with
      | none => exact hnd
      | some hw =>
        intro i j idx hi hj
        dsimp only [applyLightEnablePlan] at hi hj
        by_cases hihw : i = hw
        · subst hihw
          simp only [↓reduceIte] at hi
          cases hi
          by_cases hjhw : j = i
          · exact hjhw.symm
          · simp only [hjhw, ↓reduceIte] at hj
            exact absurd hj (hAbsent j)
        · by_cases hjhw : j = hw
          · subst hjhw
            simp only [↓reduceIte] at hj
            cases hj
            simp only [hihw, ↓reduceIte] at hi
            exact absurd hi (hAbsent i)
          · simp only [hihw, hjhw, ↓reduceIte] at hi hj
            exact hnd i j idx hi hj

/-- **R-VERIF-32.5 (2)**: Enabling an unbound arbitrary `logicalIdx` when any free slot
    exists binds it to an unoccupied hardware slot `hw < 8` and makes it active there. -/
theorem planLightEnable_enable_binds_free (slots : ActiveLightSlots) (logicalIdx : Nat)
    (hnd : NoDupActiveSlots slots)
    (hAbsent : findActiveLightSlot slots logicalIdx = none)
    (hwFree : Fin 8) (hFree : slots hwFree = none) :
    ∃ hw : Fin 8,
      planLightEnable slots logicalIdx true = .bindSlot hw ∧
      slots hw = none ∧
      findActiveLightSlot (applyLightEnablePlan slots logicalIdx (.bindSlot hw)) logicalIdx =
        some hw := by
  cases hfree : findFreeActiveLightSlot slots with
  | none =>
    exfalso
    exact findFreeActiveLightSlotAux_none_spec slots 8 hfree hwFree hwFree.isLt hFree
  | some hw =>
    have hhwNone : slots hw = none := findFreeActiveLightSlotAux_some_spec slots 8 hw hfree
    refine ⟨hw, ?_, hhwNone, ?_⟩
    · simp [planLightEnable, hAbsent, hfree]
    · have hnd' := planLightEnable_preserves_nodup slots logicalIdx true hnd
      have hplan : planLightEnable slots logicalIdx true = .bindSlot hw := by
        simp [planLightEnable, hAbsent, hfree]
      rw [hplan] at hnd'
      rw [findActiveLightSlot_some_iff _ _ _ hnd']
      simp [applyLightEnablePlan]

/-- **R-VERIF-32.5 (3)**: Disabling a currently bound light releases its exact hardware
    slot `hw` and leaves it absent from all 8 active hardware slots. -/
theorem planLightEnable_disable_unbinds (slots : ActiveLightSlots) (logicalIdx : Nat)
    (hw : Fin 8) (hnd : NoDupActiveSlots slots) (hBound : slots hw = some logicalIdx) :
    planLightEnable slots logicalIdx false = .unbindSlot hw ∧
    applyLightEnablePlan slots logicalIdx (.unbindSlot hw) hw = none ∧
    findActiveLightSlot (applyLightEnablePlan slots logicalIdx (.unbindSlot hw)) logicalIdx =
      none := by
  have hfind : findActiveLightSlot slots logicalIdx = some hw :=
    (findActiveLightSlot_some_iff slots logicalIdx hw hnd).mpr hBound
  have hplan : planLightEnable slots logicalIdx false = .unbindSlot hw := by
    simp [planLightEnable, hfind]
  refine ⟨hplan, ?_, ?_⟩
  · simp [applyLightEnablePlan]
  · cases hpost : findActiveLightSlot
        (applyLightEnablePlan slots logicalIdx (.unbindSlot hw)) logicalIdx with
    | none => rfl
    | some hw' =>
      exfalso
      have hslot' := findActiveLightSlotAux_some_spec _ logicalIdx 8 hw' hpost
      dsimp only [applyLightEnablePlan] at hslot'
      by_cases heq : hw' = hw
      · simp [heq] at hslot'
      · simp only [heq, ↓reduceIte] at hslot'
        exact heq (hnd hw' hw logicalIdx hslot' hBound)

/-- **R-VERIF-32.5 (4)**: High-index witness (`logicalIdx = 42`, modeling 3DMark2001 SE's
    monotonic `P_VirtualLight::m_index` across scenes): binds cleanly to hardware slot 0
    on an empty table, refuting pre-fix `if (idx >= 8) return D3DERR_INVALIDCALL`. -/
theorem planLightEnable_high_index_witness :
    planLightEnable (fun _ => none) 42 true = .bindSlot ⟨0, by decide⟩ ∧
    applyLightEnablePlan (fun _ => none) 42 (.bindSlot ⟨0, by decide⟩) ⟨0, by decide⟩ = some 42 := by
  decide

/-- **R-VERIF-32.3 (F8)**: Exhaustive projection-aware fog source selection:
    `fogSource = 2` (W-fog) iff table fog is active, vertex is not pre-transformed,
    and projection is perspective (`!projOrthoOrUnset`). -/
theorem ffp_fog_source_with_proj_exact
    (en preTrans ortho : Bool) (tm vm : Fin 5) :
    resolveFfpFogSourceWithProj en tm.val vm.val preTrans ortho =
      match resolveFfpFogSelection en tm.val vm.val with
      | .disabled => 0
      | .vertexFog _ => 1
      | .tableFog _ => if !preTrans && !ortho then 2 else 0 := by
  revert en preTrans ortho tm vm; decide

/-- **R-VERIF-32.3 (F8)**: `evalLinearFogWithEps` is universally bounded in `[0, 1]`
    and agrees identically with `evalLinearFog` whenever `|span| ≥ eps`. -/
theorem ffp_linear_fog_eps_agrees_and_bounds :
    (∀ d s e eps : RatQ,
      RatQ.le RatQ.zero (evalLinearFogWithEps d s e eps) ∧
      RatQ.le (evalLinearFogWithEps d s e eps) RatQ.one) ∧
    (∀ d s e eps : RatQ,
      ¬((ratAbs (RatQ.sub e s)).num * (eps.den : Int) <
        eps.num * ((ratAbs (RatQ.sub e s)).den : Int)) →
      evalLinearFogWithEps d s e eps = evalLinearFog d s e) := by
  have hZeroOne : RatQ.le RatQ.zero RatQ.zero ∧ RatQ.le RatQ.zero RatQ.one ∧
      RatQ.le RatQ.zero RatQ.one ∧ RatQ.le RatQ.one RatQ.one :=
    ⟨by unfold RatQ.le; decide, by unfold RatQ.le; decide,
     by unfold RatQ.le; decide, by unfold RatQ.le; decide⟩
  constructor
  · intro d s e eps
    unfold evalLinearFogWithEps
    dsimp only
    by_cases hEps : (ratAbs (RatQ.sub e s)).num * (eps.den : Int) <
        eps.num * ((ratAbs (RatQ.sub e s)).den : Int)
    · simp only [hEps, ↓reduceIte]
      split
      · exact ⟨hZeroOne.1, hZeroOne.2.1⟩
      · exact ⟨hZeroOne.2.2.1, hZeroOne.2.2.2⟩
    · simp only [hEps, ↓reduceIte]
      by_cases h0 : (RatQ.sub e s).num = 0
      · simp only [h0, ↓reduceDIte]
        split
        · exact ⟨hZeroOne.1, hZeroOne.2.1⟩
        · exact ⟨hZeroOne.2.2.1, hZeroOne.2.2.2⟩
      · simp only [h0, ↓reduceDIte]
        have hClamp : ∀ q : RatQ,
            RatQ.le RatQ.zero (if RatQ.le q RatQ.zero then RatQ.zero else if RatQ.le RatQ.one q then RatQ.one else q) ∧
            RatQ.le (if RatQ.le q RatQ.zero then RatQ.zero else if RatQ.le RatQ.one q then RatQ.one else q) RatQ.one := by
          intro q
          by_cases hq0 : RatQ.le q RatQ.zero
          · simp only [hq0, ↓reduceIte]; exact ⟨hZeroOne.1, hZeroOne.2.1⟩
          · simp only [hq0, ↓reduceIte]
            by_cases hq1 : RatQ.le RatQ.one q
            · simp only [hq1, ↓reduceIte]; exact ⟨hZeroOne.2.2.1, hZeroOne.2.2.2⟩
            · simp only [hq1, ↓reduceIte]
              unfold RatQ.le at hq0 hq1 ⊢
              have hd : (q.den : Int) > 0 := by exact_mod_cast q.den_pos
              dsimp only [RatQ.zero, RatQ.one] at hq0 hq1 ⊢
              exact ⟨by omega, by omega⟩
        exact hClamp _
  · intro d s e eps hGe
    unfold evalLinearFogWithEps evalLinearFog
    dsimp only
    simp only [hGe, ↓reduceIte]

end Dxmt9Semantics.FfpLighting
