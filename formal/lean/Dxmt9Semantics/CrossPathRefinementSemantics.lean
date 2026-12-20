import Dxmt9Semantics.Rat
import Dxmt9Semantics.TransformMatrixSemantics

/-!
# Cross-Path Semantic Refinement (`F-CORE-4.1`, `F-REC-1.2`, `F-BACK-5.2`)

Formal-First models and proofs for:
- `F-CORE-4.1`: SWVP `ProcessVertices` ↔ GPU FFP/VS algebraic refinement over
  row-vector transform chains `(((v * W) * V) * P) = v * ((W * V) * P)` and
  base FFP lighting (`emissive + materialAmbient * globalAmbient`, `diffuse.a`).
- `F-REC-1.2`: Public `DrawPrimitiveUP`/`DrawIndexedPrimitiveUP` vs. internal
  UP-lowered regular draw post-draw stream0/IB reset & StateBlock non-pollution
  (`R-CORE-REC-7.72`).
- `F-BACK-5.2`: Mid-Chunk Multi-CB split (`MidChunkCommitPolicy`) serial draw
  order equivalence (`slices.foldl (foldl step) s0 = slices.flatten.foldl step s0`),
  policy gating bounds, and early-completion negative control.
-/

namespace Dxmt9Semantics.CrossPathRefinement

open RatQ
open Dxmt9Semantics.TransformMatrix

-- ============================================================================
-- F-CORE-4.1: SWVP `ProcessVertices` ↔ GPU FFP/VS Algebraic Refinement
-- ============================================================================

/-- Sequential CPU `ProcessVertices` transform: `(((v * W) * V) * P)`. -/
def swvpTransformPosition (v : Vec4) (world view proj : Mat4) : Vec4 :=
  vecMulMat (vecMulMat (vecMulMat v world) view) proj

/-- Fused GPU FFP/VS transform: `v * ((W * V) * P)`. -/
def gpuTransformPosition (v : Vec4) (world view proj : Mat4) : Vec4 :=
  vecMulMat v (matMul (matMul world view) proj)

structure RgbaRat where
  r : RatQ
  g : RatQ
  b : RatQ
  a : RatQ

/-- SWVP base FFP lighting (`d3d9_pe_process_vertices_ffp.cpp:36-41`):
    `rgb = emissive + matAmbient * globalAmbient`, `a = matDiffuse.a`. -/
def swvpBaseLitColor (emissive matAmbient globalAmbient matDiffuse : RgbaRat) : RgbaRat :=
  { r := RatQ.add emissive.r (RatQ.mul matAmbient.r globalAmbient.r)
  , g := RatQ.add emissive.g (RatQ.mul matAmbient.g globalAmbient.g)
  , b := RatQ.add emissive.b (RatQ.mul matAmbient.b globalAmbient.b)
  , a := matDiffuse.a
  }

/-- GPU FFP shader base lighting (`dxmt9_ffp_ir_lower.cpp`):
    `rgb = matAmbient * globalAmbient + emissive`, `a = matDiffuse.a`. -/
def gpuBaseLitColor (emissive matAmbient globalAmbient matDiffuse : RgbaRat) : RgbaRat :=
  { r := RatQ.add (RatQ.mul matAmbient.r globalAmbient.r) emissive.r
  , g := RatQ.add (RatQ.mul matAmbient.g globalAmbient.g) emissive.g
  , b := RatQ.add (RatQ.mul matAmbient.b globalAmbient.b) emissive.b
  , a := matDiffuse.a
  }

-- ============================================================================
-- F-REC-1.2: Public vs. Internal UP Post-Draw Reset & StateBlock Isolation
-- ============================================================================

inductive UpDrawKind where
  | publicNonIndexed
  | publicIndexed
  | internalRegularLowering
  deriving DecidableEq, Repr

def UpDrawKind.ofNat? : Nat → Option UpDrawKind
  | 0 => some .publicNonIndexed
  | 1 => some .publicIndexed
  | 2 => some .internalRegularLowering
  | _ => none

structure DrawBindingShadow where
  stream0Vb : Nat
  stream0Offset : Nat
  stream0Stride : Nat
  indexBuffer : Nat
  sbRecordedStream0 : Bool
  sbRecordedIb : Bool
  deriving DecidableEq, Repr

def upPostDrawClearsStream0 (kind : UpDrawKind) (admitted : Bool) : Bool :=
  admitted && (kind == .publicNonIndexed || kind == .publicIndexed)

def upPostDrawClearsIndexBuffer (kind : UpDrawKind) (admitted : Bool) : Bool :=
  admitted && kind == .publicIndexed

/-- Post-draw binding effect (`R-CORE-REC-7.72`):
    - Public non-indexed UP clears stream0 only, preserving IB & StateBlock selection.
    - Public indexed UP clears stream0 AND IB, preserving StateBlock selection.
    - Internal UP lowering of regular draws & failed draws preserve ALL bindings. -/
def applyPostUpBindingEffect (st : DrawBindingShadow) (kind : UpDrawKind) (admitted : Bool) :
    DrawBindingShadow :=
  if !admitted then st
  else
    match kind with
    | .publicNonIndexed =>
      { st with stream0Vb := 0, stream0Offset := 0, stream0Stride := 0 }
    | .publicIndexed =>
      { st with stream0Vb := 0, stream0Offset := 0, stream0Stride := 0, indexBuffer := 0 }
    | .internalRegularLowering => st

/-- Negative control: buggy post-UP reset that pollutes a recording StateBlock AND
    mistakenly clears stream0 on internal UP lowering of regular draws. -/
def buggyPostUpBindingEffect (st : DrawBindingShadow) (_kind : UpDrawKind) : DrawBindingShadow :=
  { st with stream0Vb := 0, stream0Offset := 0, stream0Stride := 0, sbRecordedStream0 := true }

-- ============================================================================
-- F-BACK-5.2: Mid-Chunk Multi-CB Split Policy & Serial Draw Order Equivalence
-- ============================================================================

inductive MidChunkPolicy where
  | off
  | perRenderPass
  | perNRecords
  deriving DecidableEq, Repr

def MidChunkPolicy.ofNat? : Nat → Option MidChunkPolicy
  | 0 => some .off
  | 1 => some .perRenderPass
  | 2 => some .perNRecords
  | _ => none

/-- Exact Lean 4 model of `split()` in `src/dxmt9/metal/dxmt9_direct_metal_encoder_core.cpp:173`. -/
def shouldSplitSubCb (policy : MidChunkPolicy) (moreRecords passBoundary : Bool)
    (committedSubCbs recordsInWindow cap : Nat) : Bool :=
  if !moreRecords then
    false
  else
    match policy with
    | .off => false
    | .perRenderPass => passBoundary && committedSubCbs < cap
    | .perNRecords => cap > 0 && recordsInWindow ≥ cap

def shouldSplitSubCbOrd (policyOrd : Nat) (moreRecords passBoundary : Bool)
    (committedSubCbs recordsInWindow cap : Nat) : Bool :=
  if !moreRecords || policyOrd == 0 then
    false
  else if policyOrd == 1 then
    passBoundary && committedSubCbs < cap
  else if policyOrd == 2 then
    cap > 0 && recordsInWindow ≥ cap
  else
    false

/-- Exact match to `repeatIndexed = (options.midChunkPolicy == MidChunkCommitPolicy::Off)`. -/
def repeatIndexedAllowedForPolicy (policy : MidChunkPolicy) : Bool :=
  policy == .off

def repeatIndexedAllowedForPolicyOrd (policyOrd : Nat) : Bool :=
  policyOrd == 0

/-- Chunk completion readiness across `K` sub-CBs sharing one `seqId`:
    only legal once all `K` sub-CBs complete (not at `k < K`). -/
def chunkSeqIdComplete (completedSubCbs totalSubCbs : Nat) : Bool :=
  totalSubCbs > 0 && completedSubCbs ≥ totalSubCbs

def buggyEarlyChunkComplete (completedSubCbs _totalSubCbs : Nat) : Bool :=
  completedSubCbs ≥ 1

-- ============================================================================
-- Core-Only Theorems (`F-CORE-4.1`, `F-REC-1.2`, `F-BACK-5.2`)
-- ============================================================================

/-- Theorem 1 (`F-CORE-4.1`): SWVP sequential position transform `(((v * W) * V) * P)`
    equals GPU fused transform `v * ((W * V) * P)` for ALL vertices and matrices. -/
theorem swvp_gpu_position_transform_refinement (v : Vec4) (w vp p : Mat4) :
    swvpTransformPosition v w vp p = gpuTransformPosition v w vp p := by
  unfold swvpTransformPosition gpuTransformPosition
  rw [vec_mul_mat_assoc v w vp, vec_mul_mat_assoc v (matMul w vp) p]

/-- Theorem 2 (`F-CORE-4.1`): SWVP and GPU FFP base lighting produce identical
    componentwise rational RGBA outputs (`emissive + matAmb*globAmb` commutes with
    `matAmb*globAmb + emissive`, and alpha equals `matDiffuse.a`). -/
theorem swvp_gpu_ffp_base_lighting_parity (em ma ga md : RgbaRat) :
    let sw := swvpBaseLitColor em ma ga md
    let gp := gpuBaseLitColor em ma ga md
    (sw.r ≈ gp.r) ∧ (sw.g ≈ gp.g) ∧ (sw.b ≈ gp.b) ∧ (sw.a ≈ gp.a) := by
  dsimp only [swvpBaseLitColor, gpuBaseLitColor, RatQ.eqv, RatQ.add, RatQ.mul]
  refine ⟨?_, ?_, ?_, rfl⟩ <;> grind

/-- Theorem 3 (`F-REC-1.2`): Public UP draws clear stream0 (and indexed UP also clears
    IB) strictly without mutating StateBlock recorded flags (`sbRecordedStream0`,
    `sbRecordedIb`). -/
theorem public_up_resets_live_bindings_without_stateblock_pollution (st : DrawBindingShadow) :
    let sNonIdx := applyPostUpBindingEffect st .publicNonIndexed true
    let sIdx := applyPostUpBindingEffect st .publicIndexed true
    sNonIdx.stream0Vb = 0 ∧ sNonIdx.stream0Offset = 0 ∧ sNonIdx.stream0Stride = 0 ∧
    sNonIdx.indexBuffer = st.indexBuffer ∧
    sNonIdx.sbRecordedStream0 = st.sbRecordedStream0 ∧
    sNonIdx.sbRecordedIb = st.sbRecordedIb ∧
    sIdx.stream0Vb = 0 ∧ sIdx.stream0Offset = 0 ∧ sIdx.stream0Stride = 0 ∧
    sIdx.indexBuffer = 0 ∧
    sIdx.sbRecordedStream0 = st.sbRecordedStream0 ∧
    sIdx.sbRecordedIb = st.sbRecordedIb := by
  simp [applyPostUpBindingEffect]

/-- Theorem 4 (`F-REC-1.2`): Internal UP lowering of regular draws AND failed/unadmitted
    UP draws leave all live bindings and StateBlock flags completely unchanged. -/
theorem internal_up_lowering_and_failed_draw_preserve_state
    (st : DrawBindingShadow) (kind : UpDrawKind) :
    applyPostUpBindingEffect st .internalRegularLowering true = st ∧
    applyPostUpBindingEffect st kind false = st := by
  simp [applyPostUpBindingEffect]

/-- Theorem 5 (`F-REC-1.2` negative control): Refutes polluting a recording StateBlock
    and clearing live stream0 on an internal UP-lowered regular draw. -/
theorem buggy_up_polluting_sb_or_clearing_internal_refuted :
    let st : DrawBindingShadow := ⟨7, 16, 32, 9, false, false⟩
    (applyPostUpBindingEffect st .internalRegularLowering true).stream0Vb = 7 ∧
    (buggyPostUpBindingEffect st .internalRegularLowering).stream0Vb = 0 ∧
    (applyPostUpBindingEffect st .publicNonIndexed true).sbRecordedStream0 = false ∧
    (buggyPostUpBindingEffect st .publicNonIndexed).sbRecordedStream0 = true := by
  decide

/-- Theorem 6 (`F-BACK-5.2`): Splitting any chunk's draw stream into `1..K` sub-CB
    slices preserves EXACT serial draw-state execution order (`foldl` refinement). -/
theorem mid_chunk_split_preserves_serial_draw_order {S D : Type}
    (step : S → D → S) (s0 : S) (slices : List (List D)) :
    slices.foldl (fun acc sl => sl.foldl step acc) s0 =
      slices.flatten.foldl step s0 := by
  induction slices generalizing s0 with
  | nil => rfl
  | cons sl rest ih =>
    simp only [List.foldl_cons, List.flatten_cons, List.foldl_append]
    exact ih (sl.foldl step s0)

/-- Theorem 7 (`F-BACK-5.2`): `shouldSplitSubCb` never splits when policy is `Off`,
    when `moreRecords = false`, when `PerRenderPass` reaches `cap`, or when
    `PerNRecords` has `cap = 0`. -/
theorem mid_chunk_split_policy_bounds (pol : MidChunkPolicy) (more pb : Bool)
    (sub rec cap : Nat) :
    shouldSplitSubCb .off more pb sub rec cap = false ∧
    shouldSplitSubCb pol false pb sub rec cap = false ∧
    (sub ≥ cap → shouldSplitSubCb .perRenderPass more pb sub rec cap = false) ∧
    shouldSplitSubCb .perNRecords more pb sub rec 0 = false ∧
    (repeatIndexedAllowedForPolicy pol = true ↔ pol = .off) := by
  refine ⟨?_, ?_, ?_, ?_, ?_⟩
  · cases more <;> rfl
  · rfl
  · intro hge
    cases more <;> cases pb <;> simp [shouldSplitSubCb]
    omega
  · cases more <;> simp [shouldSplitSubCb]
  · cases pol <;> simp [repeatIndexedAllowedForPolicy]

/-- Theorem 8 (`F-BACK-5.2` negative control): Signaling chunk completion on sub-CB
    `1 < 3` exposes an incomplete draw prefix before sub-CB 3 completes. -/
theorem buggy_early_sub_cb_completion_refuted :
    chunkSeqIdComplete 1 3 = false ∧
    buggyEarlyChunkComplete 1 3 = true := by
  decide

end Dxmt9Semantics.CrossPathRefinement
