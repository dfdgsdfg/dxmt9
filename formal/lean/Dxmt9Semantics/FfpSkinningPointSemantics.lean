import Dxmt9Semantics.Rat

/-!
# FFP Vertex Skinning (`VERTEXBLEND`), Point Sprites & Point Size (`R-VERIF-37`)

Formalizes fixed-function vertex blending (including `D3DVBF_0WEIGHTS = 256` rigid
indexed skinning), bone-palette upload sizing, point-sprite primitive gating,
pre-transformed `POSITIONT` point-scale bypass, and special `D3DRS_POINTSIZE` tokens:
- **R-VERIF-37.1**: Closed `VertexBlendPlan` ADT (`disabled | indexedRigid0Weight | weighted`)
  and `blendMatrixUploadCount` proving indexed skinning ALWAYS uploads all 4 palette
  matrices (`0..3`), refuting the pre-fix `dxmt9_direct_metal_constants.cpp:196` bug
  that truncated `blendCount` to `1` (`0WEIGHTS`) or `2` (`1WEIGHTS`)!
- **R-VERIF-37.2**: Exact rational partition-of-unity for skinning weights and
  in-bounds bone index clamping (`min idx 3 < 4`).
- **R-VERIF-37.3**: `pointSpriteActive = isPointPrimitive && pointSpriteEnable`
  (fixing FFP triangle UV corruption in `dxmt9_direct_metal_constants.cpp:104`),
  `pointScaleActive = !preTransformed && pointScaleEnable` (fixing MSL vs Direct AIR
  divergence in `dxmt9_ffp_shaders.cpp:935`), and `isPointSizeSpecialToken` (`A2M1`,
  `A2M0`, `INST`, `CENT`, `RESZ`).
-/

namespace Dxmt9Semantics.FfpSkinningPoint

open Dxmt9Semantics

-- ============================================================================
-- 1. Vertex Blending Plan & Bone Palette Upload Count (`R-VERIF-37.1`–`37.2`)
-- ============================================================================

def kD3dVbfDisable : Nat := 0
def kD3dVbf1Weights : Nat := 1
def kD3dVbf2Weights : Nat := 2
def kD3dVbf3Weights : Nat := 3
def kD3dVbfTweening : Nat := 255
def kD3dVbf0Weights : Nat := 256

def ffpTweenActive (rawVertexBlend : Nat) (preTransformed hasPosition1 hasNormal1 : Bool) : Bool :=
  !preTransformed && rawVertexBlend == kD3dVbfTweening && (hasPosition1 || hasNormal1)

inductive VertexBlendPlan where
  | disabled
  | indexedRigid0Weight
  | weighted (weightCount : Nat) (indexed : Bool)
  deriving DecidableEq, Repr

/-- Tier-2 ADT resolver for FFP vertex blending (`dxmt9_ffp_shaders.cpp` &
    `dxmt9_ffp_ir_lower.cpp`). Supports `D3DVBF_0WEIGHTS (256)` rigid indexed
    skinning (1 bone, weight = 1, no `BLENDWEIGHT` required) as well as
    `1..3` blend weights (`2..4` bones). -/
def resolveVertexBlendPlan (rawVertexBlend : Nat) (indexedBlendEnable : Bool)
    (hasBlendWeight hasBlendIndices : Bool) : VertexBlendPlan :=
  if rawVertexBlend == kD3dVbf0Weights then
    if indexedBlendEnable && hasBlendIndices then .indexedRigid0Weight else .disabled
  else if 1 ≤ rawVertexBlend && rawVertexBlend ≤ 3 && hasBlendWeight then
    .weighted rawVertexBlend (indexedBlendEnable && hasBlendIndices)
  else
    .disabled

/-- Number of world/normal matrices (`1..4`) uploaded into `FfpVsConsts::ffpBlend*`.
    When `indexedBlendEnable` is active with any non-zero `vertexBlend` (including
    `D3DVBF_0WEIGHTS = 256` and `1WEIGHTS = 1`), vertices may index ANY slot in `0..3`,
    so all 4 palette matrices MUST be uploaded! -/
def blendMatrixUploadCount (rawVertexBlend : Nat) (indexedBlendEnable : Bool) : Nat :=
  if rawVertexBlend == kD3dVbfDisable then 1
  else if indexedBlendEnable && (rawVertexBlend == kD3dVbf0Weights || (1 ≤ rawVertexBlend && rawVertexBlend ≤ 3)) then 4
  else if 1 ≤ rawVertexBlend && rawVertexBlend ≤ 3 then rawVertexBlend + 1
  else 1

def clampBoneIndex (rawIdx : Nat) : Nat :=
  min rawIdx 3

/-- Exact rational last-bone weight `1 - sum(w_0..w_{k-1})`. -/
def lastBoneWeight (weights : List RatQ) : RatQ :=
  let sum := weights.foldl RatQ.add RatQ.zero
  RatQ.sub RatQ.one sum

-- ============================================================================
-- 2. Point Sprite, Point Scale & Special PointSize Tokens (`R-VERIF-37.3`)
-- ============================================================================

def pointSpriteActive (isPointPrimitive pointSpriteEnable : Bool) : Bool :=
  isPointPrimitive && pointSpriteEnable

def pointScaleActive (preTransformed pointScaleEnable : Bool) : Bool :=
  !preTransformed && pointScaleEnable

def kFourCcA2M1 : Nat := 0x314D3241
def kFourCcA2M0 : Nat := 0x304D3241
def kFourCcInst : Nat := 0x54534E49
def kFourCcCent : Nat := 0x544E4543
def kFourCcReszTrigger : Nat := 0x7fa05000

def isPointSizeSpecialToken (rawBits : Nat) : Bool :=
  rawBits == kFourCcA2M1 || rawBits == kFourCcA2M0 ||
  rawBits == kFourCcInst || rawBits == kFourCcCent ||
  rawBits == kFourCcReszTrigger

def clampPointSize (p minP maxP : RatQ) : RatQ :=
  if RatQ.le p minP then minP
  else if RatQ.le maxP p then maxP
  else p

-- ============================================================================
-- 3. Proved Theorems (`R-VERIF-37.1`–`37.3`)
-- ============================================================================

/-- **R-VERIF-37.1 (1)**: `D3DVBF_0WEIGHTS (256)` + `indexedBlendEnable` + `hasBlendIndices`
    selects `indexedRigid0Weight` even when `hasBlendWeight = false`. -/
theorem vertex_blend_0weights_indexed_selects_rigid (hasWeight : Bool) :
    resolveVertexBlendPlan kD3dVbf0Weights true hasWeight true = .indexedRigid0Weight ∧
    resolveVertexBlendPlan kD3dVbf0Weights false hasWeight true = .disabled ∧
    resolveVertexBlendPlan kD3dVbf0Weights true hasWeight false = .disabled := by
  cases hasWeight <;> decide

theorem ffp_tween_disables_skinning_and_requires_attr
    (indexed hasWeight hasIdx hasPos1 hasNorm1 : Bool) :
    resolveVertexBlendPlan kD3dVbfTweening indexed hasWeight hasIdx = .disabled ∧
    blendMatrixUploadCount kD3dVbfTweening indexed = 1 ∧
    ffpTweenActive kD3dVbfTweening true hasPos1 hasNorm1 = false ∧
    ffpTweenActive kD3dVbfTweening false false false = false := by
  cases indexed <;> cases hasWeight <;> cases hasIdx <;> cases hasPos1 <;> cases hasNorm1 <;> decide

/-- **R-VERIF-37.1 (2) — Indexed Palette Upload Completeness + Bug Refutation**:
    Whenever indexed skinning is active (`resolveVertexBlendPlan` uses `indexed`),
    `blendMatrixUploadCount = 4`, covering EVERY `clampBoneIndex rawIdx < 4`.
    Also refutes pre-fix `(vertexBlend & 0xff) + 1` which returned `1` for `0WEIGHTS`
    and `2` for `1WEIGHTS`, leaving palette slots `2..3` zeroed! -/
theorem vertex_blend_upload_count_covers_indexed_palette (rawIdx : Nat) :
    let buggyCount (vb : Nat) : Nat := if vb == 0 then 1 else min 4 ((vb &&& 0xff) + 1)
    (∀ vb ∈ [kD3dVbf0Weights, kD3dVbf1Weights, kD3dVbf2Weights, kD3dVbf3Weights],
      clampBoneIndex rawIdx < blendMatrixUploadCount vb true) ∧
    buggyCount kD3dVbf0Weights = 1 ∧
    buggyCount kD3dVbf1Weights = 2 ∧
    blendMatrixUploadCount kD3dVbf0Weights true = 4 ∧
    blendMatrixUploadCount kD3dVbf1Weights true = 4 := by
  refine ⟨?_, by decide, by decide, by decide, by decide⟩
  intro vb hMem
  simp only [List.mem_cons, List.not_mem_nil, or_false] at hMem
  rcases hMem with rfl | rfl | rfl | rfl <;> (change min rawIdx 3 < 4; omega)

/-- **R-VERIF-37.2 (1)**: For ANY rational weights `w0, w1, w2`, appending
    `lastBoneWeight` satisfies exact rational partition of unity `∑ w_i ≈ 1`. -/
theorem vertex_blend_weights_partition_of_unity (w0 w1 w2 : RatQ) :
    RatQ.add w0 (lastBoneWeight [w0]) ≈ RatQ.one ∧
    RatQ.add (RatQ.add w0 w1) (lastBoneWeight [w0, w1]) ≈ RatQ.one ∧
    RatQ.add (RatQ.add (RatQ.add w0 w1) w2) (lastBoneWeight [w0, w1, w2]) ≈ RatQ.one := by
  have hSubAdd : ∀ s : RatQ, RatQ.add s (RatQ.sub RatQ.one s) ≈ RatQ.one := by
    intro s
    unfold RatQ.sub RatQ.neg RatQ.add RatQ.one RatQ.ofInt RatQ.eqv
    simp only [Int.ofNat_one, Int.one_mul, Int.mul_one, Nat.one_mul, Int.natCast_mul]
    rw [Int.add_mul, Int.neg_mul]
    omega
  refine ⟨?_, ?_, ?_⟩
  · unfold lastBoneWeight
    simp only [List.foldl_cons, List.foldl_nil]
    have hz : RatQ.add RatQ.zero w0 = w0 := by
      cases w0; simp [RatQ.add, RatQ.zero, RatQ.ofInt]
    rw [hz]
    exact hSubAdd w0
  · unfold lastBoneWeight
    simp only [List.foldl_cons, List.foldl_nil]
    have hz : RatQ.add RatQ.zero w0 = w0 := by
      cases w0; simp [RatQ.add, RatQ.zero, RatQ.ofInt]
    rw [hz]
    exact hSubAdd (RatQ.add w0 w1)
  · unfold lastBoneWeight
    simp only [List.foldl_cons, List.foldl_nil]
    have hz : RatQ.add RatQ.zero w0 = w0 := by
      cases w0; simp [RatQ.add, RatQ.zero, RatQ.ofInt]
    rw [hz]
    exact hSubAdd (RatQ.add (RatQ.add w0 w1) w2)

/-- **R-VERIF-37.2 (2)**: Clamped bone index is ALWAYS strictly `< 4`. -/
theorem vertex_blend_index_clamp_in_bounds (rawIdx : Nat) :
    clampBoneIndex rawIdx < 4 := by
  unfold clampBoneIndex
  omega

/-- **R-VERIF-37.3 (1)**: `pointSpriteActive` holds iff BOTH `isPointPrimitive` AND
    `pointSpriteEnable` are true — non-point primitives (triangles/lines) NEVER override
    FFP texture coordinates with `[[point_coord]]`. -/
theorem point_sprite_requires_point_primitive (isPt en : Bool) :
    pointSpriteActive isPt en = true ↔ (isPt = true ∧ en = true) := by
  unfold pointSpriteActive
  simp [Bool.and_eq_true]

/-- **R-VERIF-37.3 (2)**: Pre-transformed `POSITIONT` vertices ALWAYS bypass point-scale
    attenuation across both MSL and Direct AIR. -/
theorem point_scale_bypassed_for_pretransformed (en : Bool) :
    pointScaleActive true en = false ∧
    pointScaleActive false en = en := by
  cases en <;> decide

/-- **R-VERIF-37.3 (3)**: All 5 vendor `D3DRS_POINTSIZE` sentinel tokens (`A2M1`, `A2M0`,
    `INST`, `CENT`, `RESZ`) are detected as special tokens (while normal float `1.0f = 0x3f800000`
    is NOT). -/
theorem point_size_special_tokens_exact :
    isPointSizeSpecialToken kFourCcA2M1 = true ∧
    isPointSizeSpecialToken kFourCcA2M0 = true ∧
    isPointSizeSpecialToken kFourCcInst = true ∧
    isPointSizeSpecialToken kFourCcCent = true ∧
    isPointSizeSpecialToken kFourCcReszTrigger = true ∧
    isPointSizeSpecialToken 0x3f800000 = false := by
  decide

/-- **R-VERIF-37.3 (4)**: Point size clamping stays within `[minP, maxP]` whenever `minP ≤ maxP`. -/
theorem point_size_clamp_in_bounds (p minP maxP : RatQ) (hOrder : RatQ.le minP maxP) :
    RatQ.le minP (clampPointSize p minP maxP) ∧
    RatQ.le (clampPointSize p minP maxP) maxP := by
  unfold clampPointSize
  by_cases h1 : RatQ.le p minP
  · simp only [h1, ↓reduceIte]
    exact ⟨by unfold RatQ.le; omega, hOrder⟩
  · by_cases h2 : RatQ.le maxP p
    · simp only [h1, h2, ↓reduceIte]
      exact ⟨hOrder, by unfold RatQ.le; omega⟩
    · simp only [h1, h2, ↓reduceIte]
      unfold RatQ.le at h1 h2 ⊢
      omega

end Dxmt9Semantics.FfpSkinningPoint
