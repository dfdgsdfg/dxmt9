import Dxmt9AirValidator.ExpandDiscard
import Dxmt9AirValidator.SymExec

/-!
# Certified AIR Validator — Symbolic Execution Soundness (`F-SHADER-3.1`)

Proves that successful symbolic execution of an `IrBlock` body
(`symExecIrBlock`) or an `AirBlock` body (`symExecAirBlock`) faithfully
simulates concrete execution (`evalIrBlock` / `evalAirBlock`) under any lawful
oracle `O`, well-typed runtime environment `env`, well-typed IR valuation
`irE`, and well-typed scratch history `sc0`.
-/

namespace Dxmt9AirValidator

-- ============================================================================
-- IR Static Type Well-Formedness (`checkIrTypeWf`) & Preservation
-- ============================================================================

private theorem scalarType_beq_iff (a b : ScalarType) : (a == b) = true ↔ a = b := by
  cases a <;> cases b <;> decide

private local instance : LawfulBEq ScalarType where
  rfl := fun {a} => (scalarType_beq_iff a a).mpr rfl
  eq_of_beq := fun {a b} h => (scalarType_beq_iff a b).mp h

private theorem sampleKind_beq_iff (a b : SampleKind) : (a == b) = true ↔ a = b := by
  cases a <;> cases b <;> decide

private local instance : LawfulBEq SampleKind where
  rfl := fun {a} => (sampleKind_beq_iff a a).mpr rfl
  eq_of_beq := fun {a b} h => (sampleKind_beq_iff a b).mp h

private theorem mem_zipWith_of_mem {α β γ : Type} {f : α → β → γ} :
    ∀ {xs : List α} {ys : List β} {z : γ},
      z ∈ List.zipWith f xs ys → ∃ a ∈ xs, ∃ b ∈ ys, z = f a b
  | [], _, _, h => by simp at h
  | _ :: _, [], _, h => by simp at h
  | x :: xr, y :: yr, z, h => by
    simp only [List.zipWith_cons_cons, List.mem_cons] at h
    rcases h with rfl | hrest
    · exact ⟨x, by simp, y, by simp, rfl⟩
    · rcases mem_zipWith_of_mem hrest with ⟨a, ha, b, hb, rfl⟩
      exact ⟨a, by simp [ha], b, by simp [hb], rfl⟩

def scalarCompat (a b : ScalarType) : Bool :=
  a == b || ((a == .int32 || a == .uint32) && (b == .int32 || b == .uint32))

def postF32 (t : ScalarType) : ScalarType :=
  if t == .float16 then .float32 else t

def irScalarOf (m : IrModule) (id : Nat) : ScalarType :=
  ((m.insts[id]?.map (·.ty)).map ValueType.scalar).getD .float32

def runtimeUniformFieldScalar : RuntimeUniformField → ScalarType
  | .rawFloat4 | .ffpPsTextureFactor | .ffpPsStageConstant
  | .ffpPsBumpEnvMat | .progVsClipPlanes | .ffpPsFogColor
  | .samplerLodBiasValue | .ffpPsBumpEnvLum | .progVsHalfPixelFixup
  | .ffpPsFogEnd | .progVsPointSize | .ffpPsFogDensity
  | .progVsPointSizeMin | .progVsPointSizeMax | .ffpPsFogStart | .fsVolatileAlphaRef => .float32
  | .ffpVsScalarU32 | .progVsClipPlaneMask | .ffpPsFogMode | .drawVolatileVertexStreamStride
  | .fsVolatileSampleMask | .ffpPsFogSource | .drawVolatileVsBoolMask | .fsVolatilePsBoolMask
  | .drawVolatileVertexBaseIndex | .fsVolatileAlphaTest
  | .drawVolatileVertexStreamOffset | .drawVolatileStreamInstanceDivisor => .int32

def instPayloadTypeOk (m : IrModule) (inst : IrInst) : Bool :=
  let t := inst.ty.scalar
  match inst.payload with
  | .constFloat _ | .constFloat4 .. => t == .float32 || t == .float16
  | .loadConstFloat .. | .loadScratch .. | .loadInput _ | .loadVertexStream .. => t == .float32
  | .constInt _ | .constUInt _ | .loadConstInt _ | .loadFunctionConstant _ =>
    t == .int32 || t == .uint32
  | .constBool _ | .loadConstBool _ => t == .bool
  | .unaryOp op src =>
    let st := irScalarOf m src
    match op with
    | .castF32ToF16 => t == .float16
    | .floatToInt => t == .int32 || t == .uint32
    | .not => t == .bool
    | .neg | .abs | .saturate => t == .float32 || (t == .float16 && st == .float16)
    | _ => t == .float32
  | .binaryOp op lhs rhs =>
    let ls := irScalarOf m lhs
    let rs := irScalarOf m rhs
    let lt := postF32 ls
    let rt := postF32 rs
    match op with
    | .dp2 | .dp3 | .dp4 | .crs | .min | .max | .slt | .sge =>
      t == .float32 || (t == .float16 && ls == .float16 && rs == .float16)
    | .div | .pow => t == .float32
    | .eq | .ne | .gt | .ge | .lt | .le =>
      t == .bool && ((ls == .float16 && rs == .float16) || scalarCompat lt rt)
    | .add | .sub | .mul =>
      (t == .float16 && ls == .float16 && rs == .float16) ||
        (scalarCompat lt rt && scalarCompat t lt)
    | .and | .or => scalarCompat lt rt && scalarCompat t lt
    | .bitAnd | .shr => t == .int32 || t == .uint32
  | .ternaryOp op aId bId cId =>
    let as := irScalarOf m aId
    let bs := irScalarOf m bId
    let cs := irScalarOf m cId
    let bt := postF32 bs
    let ct := postF32 cs
    match op with
    | .dp2Add | .mad | .lrp =>
      t == .float32 || (t == .float16 && as == .float16 && bs == .float16 && cs == .float16)
    | .cmp | .cnd =>
      (t == .float16 && as == .float16 && bs == .float16 && cs == .float16) ||
        (t != .float16 && scalarCompat t bt && scalarCompat t ct)
    | .select =>
      (t == .float16 && bs == .float16 && cs == .float16) ||
        (t != .float16 && scalarCompat t bt && scalarCompat t ct)
  | .swizzle src .. =>
    if t == .float16 then irScalarOf m src == .float16
    else scalarCompat t (postF32 (irScalarOf m src))
  | .extractLane src _ =>
    if t == .float16 then irScalarOf m src == .float16
    else scalarCompat t (postF32 (irScalarOf m src))
  | .constructVec e0 e1 e2 e3 cnt =>
    ([e0, e1, e2, e3].take cnt).all fun e =>
      if t == .float16 then irScalarOf m e == .float16
      else scalarCompat t (postF32 (irScalarOf m e))
  | .writeMaskMerge baseId valId _ =>
    if t == .float16 then irScalarOf m baseId == .float16 && irScalarOf m valId == .float16
    else scalarCompat t (postF32 (irScalarOf m baseId)) && scalarCompat t (postF32 (irScalarOf m valId))
  | .sampleTex sid kind .. =>
    match m.samplers[sid]? with
    | some sd =>
      if sd.fusedTileSlot.isSome then (t == .float32 || t == .float16)
      else if sd.isHalf && !sd.isDepth && !sd.isShadow && !(kind == .fetch4 && sd.texType == .twoD) then
        (t == .float32 || t == .float16)
      else (!sd.isDepth || !sd.isHalf) && t == .float32
    | none => t == .float32
  | .loadRuntimeUniform _ field _ => scalarCompat t (runtimeUniformFieldScalar field)
  | .phi incoming => incoming.all fun e => scalarCompat t (irScalarOf m e.2)
  | .storeScratch _ _ valId _ => postF32 (irScalarOf m valId) == .float32
  | .discard _ | .storeOutput _ _ => true

def checkIrTypeWf (m : IrModule) : Bool :=
  (List.range m.insts.size).all fun i =>
    match m.insts[i]? with
    | some inst =>
      if inst.dead then true
      else inst.result == i && instPayloadTypeOk m inst
    | none => true

theorem svalHasScalar_compat {a b : ScalarType} {v : SVal}
    (hc : scalarCompat a b = true) (hv : svalHasScalar b v) : svalHasScalar a v := by
  cases a <;> cases b <;> cases v <;> first | exact trivial | exact hv | cases hc

private theorem getD_mem_or_default {α : Type} (xs : List α) (i : Nat) (d : α) :
    xs.getD i d = d ∨ xs.getD i d ∈ xs := by
  cases h : xs[i]? with
  | none => exact Or.inl (by simp [List.getD, h])
  | some x => exact Or.inr (by simp [List.getD, h]; exact List.mem_of_getElem? h)

private theorem svalHasScalar_getD_toF32 (O : ExtOracle) {t : ScalarType} {xs : VecVal}
    (h : ∀ lane, svalHasScalar t (xs.getD lane .vUndef)) (lane : Nat) :
    svalHasScalar (postF32 t) (((match some t with | some .float16 => xs.map (toF32 O) | _ => xs)).getD lane .vUndef) := by
  cases t with
  | float16 =>
    change svalHasScalar .float32 ((xs.map (toF32 O)).getD lane .vUndef)
    simp only [List.getD, List.getElem?_map]
    cases hx : xs[lane]? with
    | none => trivial
    | some s =>
      have hs := h lane; simp only [List.getD, hx, Option.getD_some] at hs
      cases s <;> simp [toF32, svalHasScalar] at hs ⊢
  | void | bool | int32 | uint32 | float32 => exact h lane

private theorem checkIrTypeWf_at {m : IrModule} (hWf : checkIrTypeWf m = true)
    {i : Nat} {inst : IrInst} (hi : m.insts[i]? = some inst) (hd : inst.dead = false) :
    inst.result = i ∧ instPayloadTypeOk m inst = true := by
  have hlt : i < m.insts.size := by
    cases Nat.lt_or_ge i m.insts.size with
    | inl h => exact h
    | inr h =>
      have hNone : m.insts[i]? = none := Array.getElem?_eq_none h
      rw [hNone] at hi; cases hi
  have h := List.all_eq_true.mp hWf i (List.mem_range.mpr hlt)
  simp only [hi, hd, Bool.false_eq_true, ↓reduceIte, Bool.and_eq_true, beq_iff_eq] at h
  exact h

private theorem svalHasScalar_fbinS (O : ExtOracle) (op : FloatBinOp) (fm : Bool) (a b : SVal) :
    svalHasScalar .float32 (evalFbinS O op fm a b) := by
  cases a <;> cases b <;> simp [evalFbinS, svalHasScalar]

private theorem svalHasScalar_fbin16S (O : ExtOracle) (op : FloatBinOp) (fm : Bool) (a b : SVal) :
    svalHasScalar .float16 (evalFbin16S O op fm a b) := by
  cases a <;> cases b <;> simp [evalFbin16S, svalHasScalar]

private theorem svalHasScalar_getD_raw (m : IrModule) (vals : Nat → VecVal)
    (hTy : irEnvWellTyped m vals) (hDom : ∀ id, m.insts[id]? = none → vals id = [])
    (id lane : Nat) :
    svalHasScalar (irScalarOf m id) ((vals id).getD lane .vUndef) := by
  unfold irScalarOf
  cases hi : m.insts[id]? with
  | none => simp [hDom id hi, List.getD, svalHasScalar]
  | some inst =>
    simp only [Option.map_some, Option.getD_some]
    exact hTy id inst hi lane

private theorem svalHasScalar_getD_rdF32 (O : ExtOracle) (m : IrModule) (vals : Nat → VecVal)
    (hTy : irEnvWellTyped m vals) (hDom : ∀ id, m.insts[id]? = none → vals id = [])
    (id lane : Nat) :
    svalHasScalar (postF32 (irScalarOf m id))
      ((match (m.insts[id]?.map (fun x : IrInst => x.ty)).map ValueType.scalar with
        | some .float16 => (vals id).map (toF32 O) | _ => vals id).getD lane .vUndef) := by
  unfold irScalarOf
  cases hi : m.insts[id]? with
  | none => simp [hDom id hi, List.getD, svalHasScalar]
  | some inst =>
    simp only [Option.map_some, Option.getD_some]
    exact svalHasScalar_getD_toF32 O (hTy id inst hi) lane

private theorem svalHasScalar_evalIrBinaryLane (O : ExtOracle) (mm : MathMode)
    (op : BinaryKind) (lhsTy rhsTy outTy : ScalarType) (a b : SVal)
    (hA : svalHasScalar (postF32 lhsTy) a) (_hB : svalHasScalar (postF32 rhsTy) b)
    (hNotF16 : outTy ≠ .float16)
    (hOk : (match op with
      | .dp2 | .dp3 | .dp4 | .crs | .min | .max | .slt | .sge =>
        outTy == .float32 || (outTy == .float16 && lhsTy == .float16 && rhsTy == .float16)
      | .div | .pow => outTy == .float32
      | .eq | .ne | .gt | .ge | .lt | .le =>
        outTy == .bool && ((lhsTy == .float16 && rhsTy == .float16) || scalarCompat (postF32 lhsTy) (postF32 rhsTy))
      | .add | .sub | .mul =>
        (outTy == .float16 && lhsTy == .float16 && rhsTy == .float16) ||
          (scalarCompat (postF32 lhsTy) (postF32 rhsTy) && scalarCompat outTy (postF32 lhsTy))
      | .and | .or => scalarCompat (postF32 lhsTy) (postF32 rhsTy) && scalarCompat outTy (postF32 lhsTy)
      | .bitAnd | .shr => outTy == .int32 || outTy == .uint32) = true) :
    svalHasScalar outTy (evalIrBinaryLane O mm op lhsTy a b) := by
  cases op with
  | pow =>
    have hOut : outTy = .float32 := eq_of_beq hOk
    subst hOut
    cases a with
    | vF32 xa =>
      cases b with
      | vF32 xb =>
        simp only [evalIrBinaryLane]
        by_cases h0 : O.fcmp .oeq xb bitsZeroF32 = true <;> simp [h0, svalHasScalar]
      | _ => simp [evalIrBinaryLane, svalHasScalar]
    | _ =>
      cases b with
      | vF32 xb =>
        simp only [evalIrBinaryLane]
        split <;> exact trivial
      | _ => simp [evalIrBinaryLane, svalHasScalar]
  | div =>
    have hOut : outTy = .float32 := eq_of_beq hOk
    subst hOut
    cases a <;> cases b <;> simp [evalIrBinaryLane, svalHasScalar]
  | dp2 | dp3 | dp4 | crs | min | max | slt | sge =>
    simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hOk
    rcases hOk with hOut | ⟨⟨hOut, _⟩, _⟩
    · subst hOut
      have hNotF16A : ∀ x, a ≠ .vF16 x := by
        cases lhsTy <;> cases a <;> simp [postF32, svalHasScalar] at hA ⊢
      cases a with
      | vF16 x => exact absurd rfl (hNotF16A x)
      | vBool _ | vI32 _ | vF32 _ | vUndef =>
        cases b <;> simp [evalIrBinaryLane, svalHasScalar]
    · exact absurd hOut hNotF16
  | eq | ne | gt | ge | lt | le =>
    have hOut : outTy = .bool := eq_of_beq (Bool.and_eq_true _ _ |>.mp hOk).1
    subst hOut
    cases a <;> cases b <;> simp only [evalIrBinaryLane, svalHasScalar] <;> exact trivial
  | bitAnd | shr =>
    have hOut : outTy = .int32 ∨ outTy = .uint32 := by
      simpa only [Bool.or_eq_true, beq_iff_eq] using hOk
    rcases hOut with hOut | hOut <;> (subst hOut; cases a <;> cases b <;> simp only [evalIrBinaryLane, svalHasScalar] <;> exact trivial)
  | add | sub | mul =>
    simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hOk
    rcases hOk with ⟨⟨hOut, _⟩, _⟩ | ⟨_, hOL⟩
    · exact absurd hOut hNotF16
    · have ha' := svalHasScalar_compat hOL hA
      cases a <;> cases b <;> cases outTy <;> simp only [evalIrBinaryLane, svalHasScalar] at ha' ⊢ <;>
        first | exact trivial | contradiction
  | and | or =>
    have ⟨_, hOL⟩ := Bool.and_eq_true _ _ |>.mp hOk
    have ha' := svalHasScalar_compat hOL hA
    cases a <;> cases b <;> cases outTy <;> simp only [evalIrBinaryLane, svalHasScalar] at ha' ⊢ <;>
      first | exact trivial | contradiction

private theorem svalHasScalar_evalIrTernaryLane_f32 (O : ExtOracle) (mm : MathMode)
    (op : TernaryKind) (hOp : op = .mad ∨ op = .lrp) (a b c : SVal)
    (hA : ∀ x, a ≠ .vF16 x) :
    svalHasScalar .float32 (evalIrTernaryLane O mm op a b c) := by
  rcases hOp with rfl | rfl <;>
  cases a with
  | vF16 x => exact absurd rfl (hA x)
  | vBool _ | vI32 _ | vF32 _ | vUndef =>
    cases b <;> cases c <;> simp [evalIrTernaryLane, svalHasScalar]

private theorem svalHasScalar_evalIrTernaryLane_f16 (O : ExtOracle) (mm : MathMode)
    (op : TernaryKind) (hOp : op = .mad ∨ op = .lrp) (a b c : SVal)
    (hA : svalHasScalar .float16 a) :
    svalHasScalar .float16 (evalIrTernaryLane O mm op a b c) := by
  rcases hOp with rfl | rfl <;>
  cases a <;> cases b <;> cases c <;> simp [evalIrTernaryLane, svalHasScalar] at hA ⊢

private theorem svalHasScalar_zipWith3 {f : SVal → SVal → SVal → SVal} {t : ScalarType}
    (hElem : ∀ x y z, svalHasScalar t y → svalHasScalar t z → svalHasScalar t (f x y z)) :
    ∀ (xs ys zs : VecVal) (l : Nat),
      (∀ j, svalHasScalar t (ys.getD j .vUndef)) →
      (∀ j, svalHasScalar t (zs.getD j .vUndef)) →
      svalHasScalar t ((zipWith3 f xs ys zs).getD l .vUndef)
  | [], _, _, _, _, _ => trivial
  | _ :: _, [], _, _, _, _ => trivial
  | _ :: _, _ :: _, [], _, _, _ => trivial
  | x :: xr, y :: yr, z :: zr, 0, hy, hz => by
    have hy0 := hy 0; have hz0 := hz 0
    simp only [List.getD, List.getElem?_cons_zero, Option.getD_some] at hy0 hz0 ⊢
    exact hElem x y z hy0 hz0
  | _ :: xr, _ :: yr, _ :: zr, k + 1, hy, hz =>
    svalHasScalar_zipWith3 hElem xr yr zr k (fun j => hy (j + 1)) (fun j => hz (j + 1))

private theorem svalHasScalar_zipWith3_any {f : SVal → SVal → SVal → SVal} {t : ScalarType}
    (hElem : ∀ x y z, svalHasScalar t (f x y z)) :
    ∀ (xs ys zs : VecVal) (l : Nat),
      svalHasScalar t ((zipWith3 f xs ys zs).getD l .vUndef)
  | [], _, _, _ => trivial
  | _ :: _, [], _, _ => trivial
  | _ :: _, _ :: _, [], _ => trivial
  | x :: _, y :: _, z :: _, 0 => by
    simp only [zipWith3, List.getD, List.getElem?_cons_zero, Option.getD_some]
    exact hElem x y z
  | _ :: xr, _ :: yr, _ :: zr, k + 1 =>
    svalHasScalar_zipWith3_any hElem xr yr zr k

private theorem svalHasScalar_zipWith3_of_a {f : SVal → SVal → SVal → SVal} {t : ScalarType}
    (hElem : ∀ x y z, svalHasScalar t x → svalHasScalar t (f x y z)) :
    ∀ (xs ys zs : VecVal) (l : Nat),
      (∀ j, svalHasScalar t (xs.getD j .vUndef)) →
      svalHasScalar t ((zipWith3 f xs ys zs).getD l .vUndef)
  | [], _, _, _, _ => trivial
  | _ :: _, [], _, _, _ => trivial
  | _ :: _, _ :: _, [], _, _ => trivial
  | x :: _, y :: _, z :: _, 0, hx => by
    have hx0 := hx 0
    simp only [zipWith3, List.getD, List.getElem?_cons_zero, Option.getD_some] at hx0 ⊢
    exact hElem x y z hx0
  | _ :: xr, _ :: yr, _ :: zr, k + 1, hx =>
    svalHasScalar_zipWith3_of_a hElem xr yr zr k (fun j => hx (j + 1))

private theorem svalHasScalar_zipWith3_f32_of_notF16 {f : SVal → SVal → SVal → SVal}
    (hElem : ∀ x y z, (∀ w, x ≠ .vF16 w) → svalHasScalar .float32 (f x y z)) :
    ∀ (xs ys zs : VecVal) (l : Nat),
      (∀ j w, xs.getD j .vUndef ≠ .vF16 w) →
      svalHasScalar .float32 ((zipWith3 f xs ys zs).getD l .vUndef)
  | [], _, _, _, _ => trivial
  | _ :: _, [], _, _, _ => trivial
  | _ :: _, _ :: _, [], _, _ => trivial
  | x :: _, y :: _, z :: _, 0, hx => by
    have hx0 := hx 0
    simp only [zipWith3, List.getD, List.getElem?_cons_zero, Option.getD_some] at hx0 ⊢
    exact hElem x y z hx0
  | _ :: xr, _ :: yr, _ :: zr, k + 1, hx =>
    svalHasScalar_zipWith3_f32_of_notF16 hElem xr yr zr k (fun j => hx (j + 1))

private theorem svalHasScalar_map_getD {f : SVal → SVal} {t : ScalarType} {xs : VecVal} {lane : Nat}
    (h : ∀ s, xs[lane]? = some s → svalHasScalar t (f s)) :
    svalHasScalar t ((xs.map f).getD lane .vUndef) := by
  simp only [List.getD, List.getElem?_map]
  cases hx : xs[lane]? with
  | none => trivial
  | some s => exact h s hx

private theorem binaryKind_isCmp_iff (op : BinaryKind) :
    (op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le) = true →
    op = .eq ∨ op = .ne ∨ op = .gt ∨ op = .ge ∨ op = .lt ∨ op = .le := by
  cases op <;> intro h <;> first | exact Or.inl rfl | exact Or.inr (Or.inl rfl) | exact Or.inr (Or.inr (Or.inl rfl)) | exact Or.inr (Or.inr (Or.inr (Or.inl rfl))) | exact Or.inr (Or.inr (Or.inr (Or.inr (Or.inl rfl)))) | exact Or.inr (Or.inr (Or.inr (Or.inr (Or.inr rfl)))) | cases h

private theorem binaryPayload_f16_ok (op : BinaryKind) (ls rs : ScalarType)
    (h : (match op with
      | .dp2 | .dp3 | .dp4 | .crs | .min | .max | .slt | .sge =>
        ScalarType.float16 == .float32 || (ScalarType.float16 == .float16 && ls == .float16 && rs == .float16)
      | .div | .pow => ScalarType.float16 == .float32
      | .eq | .ne | .gt | .ge | .lt | .le =>
        ScalarType.float16 == .bool && ((ls == .float16 && rs == .float16) || scalarCompat (postF32 ls) (postF32 rs))
      | .add | .sub | .mul =>
        (ScalarType.float16 == .float16 && ls == .float16 && rs == .float16) ||
          (scalarCompat (postF32 ls) (postF32 rs) && scalarCompat .float16 (postF32 ls))
      | .and | .or => scalarCompat (postF32 ls) (postF32 rs) && scalarCompat .float16 (postF32 ls)
      | .bitAnd | .shr => ScalarType.float16 == .int32 || ScalarType.float16 == .uint32) = true) :
    (op = .add ∨ op = .sub ∨ op = .mul ∨ op = .min ∨ op = .max ∨ op = .slt ∨ op = .sge ∨
     op = .dp2 ∨ op = .dp3 ∨ op = .dp4 ∨ op = .crs) ∧ ls = .float16 ∧ rs = .float16 := by
  cases op <;> simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq,
    show (ScalarType.float16 == .float32) = false by decide,
    show (ScalarType.float16 == .bool) = false by decide,
    show (ScalarType.float16 == .int32) = false by decide,
    show (ScalarType.float16 == .uint32) = false by decide,
    beq_self_eq_true, Bool.true_and, Bool.false_and, Bool.false_or, Bool.or_false] at h
  all_goals first
    | exact ⟨by simp, h.1, h.2⟩
    | (rcases h with ⟨h1, h2⟩ | ⟨_, hOL⟩; exact ⟨by simp, h1, h2⟩; cases ls <;> cases hOL)
    | (have hOL := h.2; cases ls <;> cases hOL)
    | cases h

private theorem binaryPayload_cmp16_bool (op : BinaryKind) (ls rs outTy : ScalarType)
    (hCmp : (op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le) = true)
    (h : (match op with
      | .dp2 | .dp3 | .dp4 | .crs | .min | .max | .slt | .sge =>
        outTy == .float32 || (outTy == .float16 && ls == .float16 && rs == .float16)
      | .div | .pow => outTy == .float32
      | .eq | .ne | .gt | .ge | .lt | .le =>
        outTy == .bool && ((ls == .float16 && rs == .float16) || scalarCompat (postF32 ls) (postF32 rs))
      | .add | .sub | .mul =>
        (outTy == .float16 && ls == .float16 && rs == .float16) ||
          (scalarCompat (postF32 ls) (postF32 rs) && scalarCompat outTy (postF32 ls))
      | .and | .or => scalarCompat (postF32 ls) (postF32 rs) && scalarCompat outTy (postF32 ls)
      | .bitAnd | .shr => outTy == .int32 || outTy == .uint32) = true) :
    outTy = .bool := by
  rcases binaryKind_isCmp_iff op hCmp with rfl | rfl | rfl | rfl | rfl | rfl <;>
    exact eq_of_beq (Bool.and_eq_true _ _ |>.mp h).1

private theorem binaryPayload_useF16_info (op : BinaryKind) (ls rs outTy : ScalarType)
    (hNotSpec : op ≠ .dp2 ∧ op ≠ .dp3 ∧ op ≠ .dp4 ∧ op ≠ .crs)
    (hU : (outTy == .float16 ||
      ((op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le) &&
       (ls == .float16 && rs == .float16))) = true)
    (hPay : (match op with
      | .dp2 | .dp3 | .dp4 | .crs | .min | .max | .slt | .sge =>
        outTy == .float32 || (outTy == .float16 && ls == .float16 && rs == .float16)
      | .div | .pow => outTy == .float32
      | .eq | .ne | .gt | .ge | .lt | .le =>
        outTy == .bool && ((ls == .float16 && rs == .float16) || scalarCompat (postF32 ls) (postF32 rs))
      | .add | .sub | .mul =>
        (outTy == .float16 && ls == .float16 && rs == .float16) ||
          (scalarCompat (postF32 ls) (postF32 rs) && scalarCompat outTy (postF32 ls))
      | .and | .or => scalarCompat (postF32 ls) (postF32 rs) && scalarCompat outTy (postF32 ls)
      | .bitAnd | .shr => outTy == .int32 || outTy == .uint32) = true) :
    (op = .add ∨ op = .sub ∨ op = .mul ∨ op = .min ∨ op = .max ∨ op = .slt ∨ op = .sge ∨
     op = .eq ∨ op = .ne ∨ op = .gt ∨ op = .ge ∨ op = .lt ∨ op = .le) ∧ ls = .float16 ∧ rs = .float16 := by
  cases op with
  | dp2 => exact absurd rfl hNotSpec.1
  | dp3 => exact absurd rfl hNotSpec.2.1
  | dp4 => exact absurd rfl hNotSpec.2.2.1
  | crs => exact absurd rfl hNotSpec.2.2.2
  | div | pow | bitAnd | shr =>
    have hT : outTy = .float16 := by
      simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hU
      rcases hU with h | ⟨hC, _⟩
      · exact h
      · rcases hC with (((((h | h) | h) | h) | h) | h) <;> cases h
    subst hT; simp at hPay
  | and | or =>
    have hT : outTy = .float16 := by
      simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hU
      rcases hU with h | ⟨hC, _⟩
      · exact h
      · rcases hC with (((((h | h) | h) | h) | h) | h) <;> cases h
    subst hT
    have hOL := (Bool.and_eq_true _ _ |>.mp hPay).2
    cases ls <;> cases hOL
  | min | max | slt | sge =>
    have hT : outTy = .float16 := by
      simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hU
      rcases hU with h | ⟨hC, _⟩
      · exact h
      · rcases hC with (((((h | h) | h) | h) | h) | h) <;> cases h
    subst hT
    simp only [show (ScalarType.float16 == .float32) = false by decide, beq_self_eq_true,
               Bool.false_or, Bool.true_and, Bool.and_eq_true, beq_iff_eq] at hPay
    exact ⟨by simp, hPay.1, hPay.2⟩
  | add | sub | mul =>
    have hT : outTy = .float16 := by
      simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hU
      rcases hU with h | ⟨hC, _⟩
      · exact h
      · rcases hC with (((((h | h) | h) | h) | h) | h) <;> cases h
    subst hT
    simp only [beq_self_eq_true, Bool.true_and, Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hPay
    rcases hPay with ⟨hL, hR⟩ | ⟨_, hOL⟩
    · exact ⟨by simp, hL, hR⟩
    · cases ls <;> cases hOL
  | eq | ne | gt | ge | lt | le =>
    have hT : outTy = .bool := eq_of_beq (Bool.and_eq_true _ _ |>.mp hPay).1
    subst hT
    simp only [show (ScalarType.bool == .float16) = false by decide, Bool.false_or,
               Bool.and_eq_true, beq_iff_eq] at hU
    exact ⟨by simp, hU.2.1, hU.2.2⟩

private theorem binaryPayload_compat_info (op : BinaryKind) (ls rs outTy : ScalarType)
    (hU : (outTy == .float16 ||
      ((op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le) &&
       (ls == .float16 && rs == .float16))) = false)
    (hPay : (match op with
      | .dp2 | .dp3 | .dp4 | .crs | .min | .max | .slt | .sge =>
        outTy == .float32 || (outTy == .float16 && ls == .float16 && rs == .float16)
      | .div | .pow => outTy == .float32
      | .eq | .ne | .gt | .ge | .lt | .le =>
        outTy == .bool && ((ls == .float16 && rs == .float16) || scalarCompat (postF32 ls) (postF32 rs))
      | .add | .sub | .mul =>
        (outTy == .float16 && ls == .float16 && rs == .float16) ||
          (scalarCompat (postF32 ls) (postF32 rs) && scalarCompat outTy (postF32 ls))
      | .and | .or => scalarCompat (postF32 ls) (postF32 rs) && scalarCompat outTy (postF32 ls)
      | .bitAnd | .shr => outTy == .int32 || outTy == .uint32) = true) :
    (op = .dp2 ∨ op = .dp3 ∨ op = .dp4 ∨ op = .crs ∨ op = .min ∨ op = .max ∨ op = .slt ∨ op = .sge ∨ op = .div ∨ op = .pow ∨ op = .bitAnd ∨ op = .shr) ∨
      scalarCompat (postF32 ls) (postF32 rs) = true := by
  cases op with
  | dp2 | dp3 | dp4 | crs | min | max | slt | sge | div | pow | bitAnd | shr =>
    exact Or.inl (by simp)
  | and | or =>
    exact Or.inr (Bool.and_eq_true _ _ |>.mp hPay).1
  | add | sub | mul =>
    simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hPay
    rcases hPay with ⟨⟨hT, _⟩, _⟩ | ⟨hLR, _⟩
    · simp [hT] at hU
    · exact Or.inr hLR
  | eq | ne | gt | ge | lt | le =>
    simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hPay
    rcases hPay with ⟨_, ⟨hL, hR⟩ | hC⟩
    · simp only [show (BinaryKind.eq == .eq) = true by decide,
                 show (BinaryKind.ne == .ne) = true by decide,
                 show (BinaryKind.gt == .gt) = true by decide,
                 show (BinaryKind.ge == .ge) = true by decide,
                 show (BinaryKind.lt == .lt) = true by decide,
                 show (BinaryKind.le == .le) = true by decide,
                 Bool.true_or, Bool.or_true,
                 hL, hR, beq_self_eq_true, Bool.and_self] at hU
      cases hU
    · exact Or.inr hC

private theorem evalIrBinaryLane_f16_hasScalar (O : ExtOracle) (mm : MathMode)
    (op : BinaryKind) (lty : ScalarType) (a b : SVal)
    (hOp : op = .add ∨ op = .sub ∨ op = .mul ∨ op = .min ∨ op = .max ∨ op = .slt ∨ op = .sge)
    (ha : svalHasScalar .float16 a) (hb : svalHasScalar .float16 b) :
    svalHasScalar .float16 (evalIrBinaryLane O mm op lty a b) := by
  rcases hOp with rfl | rfl | rfl | rfl | rfl | rfl | rfl <;>
    cases a <;> cases b <;> simp [evalIrBinaryLane, svalHasScalar] at ha hb ⊢

private theorem evalIrBinaryLane_cmp_hasScalar (O : ExtOracle) (mm : MathMode)
    (op : BinaryKind) (lty : ScalarType) (a b : SVal)
    (hOp : op = .eq ∨ op = .ne ∨ op = .gt ∨ op = .ge ∨ op = .lt ∨ op = .le) :
    svalHasScalar .bool (evalIrBinaryLane O mm op lty a b) := by
  rcases hOp with rfl | rfl | rfl | rfl | rfl | rfl <;>
    cases a <;> cases b <;> simp [evalIrBinaryLane, svalHasScalar]

private theorem evalIrBinaryZip_hasScalar (O : ExtOracle) (mm : MathMode)
    (m : IrModule) (vals : Nat → VecVal) (inst : IrInst)
    (op : BinaryKind) (lhs rhs : Nat) (lane : Nat)
    (hNotSpec : op ≠ .dp2 ∧ op ≠ .dp3 ∧ op ≠ .dp4 ∧ op ≠ .crs)
    (hTy : irEnvWellTyped m vals) (hDom : ∀ id, m.insts[id]? = none → vals id = [])
    (hPayOk : (match op with
      | .dp2 | .dp3 | .dp4 | .crs | .min | .max | .slt | .sge =>
        inst.ty.scalar == .float32 || (inst.ty.scalar == .float16 && irScalarOf m lhs == .float16 && irScalarOf m rhs == .float16)
      | .div | .pow => inst.ty.scalar == .float32
      | .eq | .ne | .gt | .ge | .lt | .le =>
        inst.ty.scalar == .bool && ((irScalarOf m lhs == .float16 && irScalarOf m rhs == .float16) || scalarCompat (postF32 (irScalarOf m lhs)) (postF32 (irScalarOf m rhs)))
      | .add | .sub | .mul =>
        (inst.ty.scalar == .float16 && irScalarOf m lhs == .float16 && irScalarOf m rhs == .float16) ||
          (scalarCompat (postF32 (irScalarOf m lhs)) (postF32 (irScalarOf m rhs)) && scalarCompat inst.ty.scalar (postF32 (irScalarOf m lhs)))
      | .and | .or => scalarCompat (postF32 (irScalarOf m lhs)) (postF32 (irScalarOf m rhs)) && scalarCompat inst.ty.scalar (postF32 (irScalarOf m lhs))
      | .bitAnd | .shr => inst.ty.scalar == .int32 || inst.ty.scalar == .uint32) = true) :
    let lhsTy := (Option.map ValueType.scalar (Option.map (fun x : IrInst => x.ty) m.insts[lhs]?)).getD .float32
    let rhsTy := (Option.map ValueType.scalar (Option.map (fun x : IrInst => x.ty) m.insts[rhs]?)).getD .float32
    let isCmp := op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le
    let useF16 := inst.ty.scalar == .float16 || (isCmp && lhsTy == .float16 && rhsTy == .float16)
    let av := if useF16 then vals lhs else match Option.map ValueType.scalar (Option.map (fun x : IrInst => x.ty) m.insts[lhs]?) with | some .float16 => (vals lhs).map (toF32 O) | _ => vals lhs
    let bv := if useF16 then vals rhs else match Option.map ValueType.scalar (Option.map (fun x : IrInst => x.ty) m.insts[rhs]?) with | some .float16 => (vals rhs).map (toF32 O) | _ => vals rhs
    svalHasScalar inst.ty.scalar ((List.zipWith (evalIrBinaryLane O mm op lhsTy) av bv).getD lane .vUndef) := by
  have hRaw := svalHasScalar_getD_raw m vals hTy hDom
  have hRd := svalHasScalar_getD_rdF32 O m vals hTy hDom
  dsimp only
  have hLhsEq : (Option.map ValueType.scalar (Option.map (fun x : IrInst => x.ty) m.insts[lhs]?)).getD .float32 = irScalarOf m lhs := by
    simp [irScalarOf, Option.map_map, Function.comp_def]
  have hRhsEq : (Option.map ValueType.scalar (Option.map (fun x : IrInst => x.ty) m.insts[rhs]?)).getD .float32 = irScalarOf m rhs := by
    simp [irScalarOf, Option.map_map, Function.comp_def]
  rw [hLhsEq, hRhsEq]
  by_cases h16 : (inst.ty.scalar == .float16) = true
  · have h16Eq : inst.ty.scalar = .float16 := eq_of_beq h16
    have ⟨hOpAll, hL16, hR16⟩ := binaryPayload_f16_ok op (irScalarOf m lhs) (irScalarOf m rhs) (h16Eq ▸ hPayOk)
    have hOp7 : op = .add ∨ op = .sub ∨ op = .mul ∨ op = .min ∨ op = .max ∨ op = .slt ∨ op = .sge := by
      rcases hOpAll with h | h | h | h | h | h | h | rfl | rfl | rfl | rfl
      · exact Or.inl h
      · exact Or.inr (Or.inl h)
      · exact Or.inr (Or.inr (Or.inl h))
      · exact Or.inr (Or.inr (Or.inr (Or.inl h)))
      · exact Or.inr (Or.inr (Or.inr (Or.inr (Or.inl h))))
      · exact Or.inr (Or.inr (Or.inr (Or.inr (Or.inr (Or.inl h)))))
      · exact Or.inr (Or.inr (Or.inr (Or.inr (Or.inr (Or.inr h)))))
      · exact absurd rfl hNotSpec.1
      · exact absurd rfl hNotSpec.2.1
      · exact absurd rfl hNotSpec.2.2.1
      · exact absurd rfl hNotSpec.2.2.2
    rw [h16Eq]; simp only [beq_self_eq_true, Bool.true_or, ↓reduceIte, List.getD, List.getElem?_zipWith]
    cases hA : (vals lhs)[lane]? with
    | none => trivial
    | some a =>
      cases hB : (vals rhs)[lane]? with
      | none => trivial
      | some b =>
        have ha := hRaw lhs lane; simp only [List.getD, hA, Option.getD_some, hL16] at ha
        have hb := hRaw rhs lane; simp only [List.getD, hB, Option.getD_some, hR16] at hb
        exact evalIrBinaryLane_f16_hasScalar O mm op (irScalarOf m lhs) a b hOp7 ha hb
  · by_cases hCmp16 : ((op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le) &&
        irScalarOf m lhs == .float16 && irScalarOf m rhs == .float16) = true
    · have hIsCmp := (Bool.and_eq_true _ _ |>.mp (Bool.and_eq_true _ _ |>.mp hCmp16).1).1
      have hCmpOp := binaryKind_isCmp_iff op hIsCmp
      have hOutB : inst.ty.scalar = .bool := by
        rcases hCmpOp with rfl | rfl | rfl | rfl | rfl | rfl <;>
          exact eq_of_beq (Bool.and_eq_true _ _ |>.mp hPayOk).1
      rw [hOutB]
      simp only [show (ScalarType.bool == .float16) = false by decide, hCmp16, Bool.false_or, ↓reduceIte,
                 List.getD, List.getElem?_zipWith]
      cases (vals lhs)[lane]? with
      | none => trivial
      | some a =>
        cases (vals rhs)[lane]? with
        | none => trivial
        | some b => exact evalIrBinaryLane_cmp_hasScalar O mm op (irScalarOf m lhs) a b hCmpOp
    · have hNotCmp16 := Bool.eq_false_iff.mpr hCmp16
      have hNotF16 : inst.ty.scalar ≠ .float16 := fun h => h16 (beq_iff_eq.mpr h)
      simp only [h16, hNotCmp16, Bool.false_or, Bool.false_eq_true, ↓reduceIte, List.getD, List.getElem?_zipWith]
      cases hA : (match Option.map ValueType.scalar (Option.map (fun x : IrInst => x.ty) m.insts[lhs]?) with | some .float16 => (vals lhs).map (toF32 O) | _ => vals lhs)[lane]? with
      | none => trivial
      | some a =>
        cases hB : (match Option.map ValueType.scalar (Option.map (fun x : IrInst => x.ty) m.insts[rhs]?) with | some .float16 => (vals rhs).map (toF32 O) | _ => vals rhs)[lane]? with
        | none => trivial
        | some b =>
          have ha := hRd lhs lane; rw [List.getD, hA, Option.getD_some] at ha
          have hb := hRd rhs lane; rw [List.getD, hB, Option.getD_some] at hb
          exact svalHasScalar_evalIrBinaryLane O mm op (irScalarOf m lhs) (irScalarOf m rhs) inst.ty.scalar a b ha hb hNotF16 hPayOk

private theorem svalHasScalar_fdot2_f32 (O : ExtOracle) {a0 a1 b0 b1 : SVal}
    (h0 : ∀ x, a0 ≠ .vF16 x) : svalHasScalar .float32 (evalFdot2S O a0 a1 b0 b1) := by
  unfold evalFdot2S; split <;> first | exact trivial | exact absurd rfl (h0 _)

private theorem svalHasScalar_fdot2_f16 (O : ExtOracle) {a0 a1 b0 b1 : SVal}
    (h0 : svalHasScalar .float16 a0) : svalHasScalar .float16 (evalFdot2S O a0 a1 b0 b1) := by
  unfold evalFdot2S; split <;> first | exact trivial | cases h0

private theorem svalHasScalar_fdot3_f32 (O : ExtOracle) {a0 a1 a2 b0 b1 b2 : SVal}
    (h0 : ∀ x, a0 ≠ .vF16 x) : svalHasScalar .float32 (evalFdot3S O a0 a1 a2 b0 b1 b2) := by
  unfold evalFdot3S; split <;> first | exact trivial | exact absurd rfl (h0 _)

private theorem svalHasScalar_fdot3_f16 (O : ExtOracle) {a0 a1 a2 b0 b1 b2 : SVal}
    (h0 : svalHasScalar .float16 a0) : svalHasScalar .float16 (evalFdot3S O a0 a1 a2 b0 b1 b2) := by
  unfold evalFdot3S; split <;> first | exact trivial | cases h0

private theorem svalHasScalar_fdot4_f32 (O : ExtOracle) {a0 a1 a2 a3 b0 b1 b2 b3 : SVal}
    (h0 : ∀ x, a0 ≠ .vF16 x) : svalHasScalar .float32 (evalFdot4S O a0 a1 a2 a3 b0 b1 b2 b3) := by
  unfold evalFdot4S; split <;> first | exact trivial | exact absurd rfl (h0 _)

private theorem svalHasScalar_fdot4_f16 (O : ExtOracle) {a0 a1 a2 a3 b0 b1 b2 b3 : SVal}
    (h0 : svalHasScalar .float16 a0) : svalHasScalar .float16 (evalFdot4S O a0 a1 a2 a3 b0 b1 b2 b3) := by
  unfold evalFdot4S; split <;> first | exact trivial | cases h0

private theorem svalHasScalar_not_vF16 {t : ScalarType} {s : SVal}
    (h : svalHasScalar (postF32 t) s) : ∀ x, s ≠ .vF16 x := by
  cases t <;> cases s <;> simp [postF32, svalHasScalar] at h ⊢

theorem evalIrInst_preserves_typeWf (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (m : IrModule) (hTypeWf : checkIrTypeWf m = true)
    (hEnv : envWellTyped O m.toCfg env)
    (prevBb instIdx : Nat) (irSt : IrExecState)
    (hTy : irEnvWellTyped m irSt.vals)
    (hDom : ∀ id, m.insts[id]? = none → irSt.vals id = [])
    (hScF32 : ∀ sid idx lane, svalHasScalar .float32 ((irSt.scratches sid idx).getD lane .vUndef)) :
    irEnvWellTyped m (evalIrInst O mm m env prevBb irSt instIdx).vals ∧
    (∀ id, m.insts[id]? = none → (evalIrInst O mm m env prevBb irSt instIdx).vals id = []) ∧
    (∀ sid idx lane, svalHasScalar .float32 (((evalIrInst O mm m env prevBb irSt instIdx).scratches sid idx).getD lane .vUndef)) := by
  have ⟨hRuLen, hRuF32, _, _, hCfLen, hCfF32, _, hTcLen, hTcF32, hVsTy, _, _, hInTyOk, _, _, hSmpTy⟩ := hEnv
  have hRd := svalHasScalar_getD_rdF32 O m irSt.vals hTy hDom
  have hRaw := svalHasScalar_getD_raw m irSt.vals hTy hDom
  unfold evalIrInst
  cases hi : m.insts[instIdx]? with
  | none => exact ⟨hTy, hDom, hScF32⟩
  | some inst =>
    cases hd : inst.dead with
    | true => simp only [hd, ↓reduceIte]; exact ⟨hTy, hDom, hScF32⟩
    | false =>
      simp only [hd, Bool.false_eq_true, ↓reduceIte]
      have ⟨hResEq, hPayOk⟩ := checkIrTypeWf_at hTypeWf hi hd
      have hSetVal : ∀ (v : VecVal), (∀ lane, svalHasScalar inst.ty.scalar (v.getD lane .vUndef)) →
          irEnvWellTyped m (setVal irSt.vals inst.result v) ∧
          (∀ id, m.insts[id]? = none → setVal irSt.vals inst.result v id = []) ∧
          (∀ sid idx lane, svalHasScalar .float32 ((irSt.scratches sid idx).getD lane .vUndef)) := by
        intro v hv
        refine ⟨?_, ?_, hScF32⟩
        · intro id inst' hi' lane
          unfold setVal
          by_cases hEq : id = inst.result
          · subst hEq; rw [hResEq] at hi'; rw [hi] at hi'; injection hi' with h; subst h
            simp only [beq_self_eq_true, ↓reduceIte]; exact hv lane
          · simp only [beq_false_of_ne hEq, Bool.false_eq_true, ↓reduceIte]
            exact hTy id inst' hi' lane
        · intro id hNone
          unfold setVal
          have hne : id ≠ inst.result := by
            intro heq; subst heq; rw [hResEq, hi] at hNone; cases hNone
          simp only [beq_false_of_ne hne, Bool.false_eq_true, ↓reduceIte]
          exact hDom id hNone
      cases hp : inst.payload with
      | phi incoming =>
        simp only [hp, instPayloadTypeOk] at hPayOk ⊢
        cases hf : incoming.find? (fun e => e.1 == prevBb) with
        | none => exact ⟨hTy, hDom, hScF32⟩
        | some pair =>
          rcases pair with ⟨pred, valId⟩
          have hMem := List.mem_of_find?_eq_some hf
          have hComp := List.all_eq_true.mp hPayOk (pred, valId) hMem
          apply hSetVal
          intro lane
          apply svalHasScalar_compat hComp
          unfold irScalarOf
          cases hvi : m.insts[valId]? with
          | none => simp [hDom valId hvi, List.getD, svalHasScalar]
          | some vi => simp only [Option.map_some, Option.getD_some]; exact hTy valId vi hvi lane
      | discard dOpt =>
        unfold evalIrInstNonPhi; simp only [hp]
        cases dOpt with
        | none => exact ⟨hTy, hDom, hScF32⟩
        | some condId =>
          dsimp only; split <;> exact ⟨hTy, hDom, hScF32⟩
      | storeOutput _ _ =>
        unfold evalIrInstNonPhi; simp only [hp]
        exact ⟨hTy, hDom, hScF32⟩
      | storeScratch sid idxId valId mask =>
        simp only [hp, instPayloadTypeOk] at hPayOk ⊢
        unfold evalIrInstNonPhi; simp only [hp]
        by_cases hm0 : (mask == 0) = true
        · simp only [hm0, ↓reduceIte]; exact ⟨hTy, hDom, hScF32⟩
        · simp only [hm0, Bool.false_eq_true, ↓reduceIte]
          cases hG0 : (irSt.vals idxId).getD 0 .vUndef with
          | vI32 iw =>
            refine ⟨hTy, hDom, ?_⟩
            intro s' i' lane
            unfold setScratch
            by_cases hSc : (s' == sid && i' == (clampI32Range iw 0 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1))).toNat) = true
            · simp only [hSc, ↓reduceIte]
              have hScEq' : s' = sid ∧ i' = (clampI32Range iw 0 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1))).toNat := by
                simpa [Bool.and_eq_true, beq_iff_eq] using hSc
              rcases hScEq' with ⟨rfl, rfl⟩
              have hValF : ∀ l, svalHasScalar .float32
                  ((match ((fun j => m.insts[j]?.map (fun x : IrInst => x.ty)) valId).map ValueType.scalar with
                    | some .float16 => (irSt.vals valId).map (toF32 O) | _ => irSt.vals valId).getD l .vUndef) := by
                intro l
                have hEq : postF32 (irScalarOf m valId) = .float32 := eq_of_beq hPayOk
                rw [← hEq]; exact hRd valId l
              by_cases hF : (mask == 0xf) = true
              · simp only [hF, ↓reduceIte]; exact hValF lane
              · simp only [hF, Bool.false_eq_true, ↓reduceIte, writeMaskMergeVec]
                by_cases hlt : lane < 4
                · simp only [List.getD, List.getElem?_map, List.getElem?_range hlt, Option.map_some, Option.getD_some]
                  by_cases hBit : ((mask &&& (1 <<< lane)) != 0) = true
                  · simp only [hBit, ↓reduceIte]
                    exact hValF lane
                  · simp only [hBit, Bool.false_eq_true, ↓reduceIte]
                    exact hScF32 s' _ lane
                · rw [List.getD]
                  have hGe : ((List.range 4).map fun c =>
                      if (mask &&& (1 <<< c)) != 0 then
                        (match ((fun j => m.insts[j]?.map (fun x : IrInst => x.ty)) valId).map ValueType.scalar with
                         | some .float16 => (irSt.vals valId).map (toF32 O) | _ => irSt.vals valId).getD c .vUndef
                      else (irSt.scratches s' (clampI32Range iw 0 (UInt32.ofNat (m.toCfg.scratchCounts.getD s' 1 - 1))).toNat).getD c .vUndef).length ≤ lane := by
                    simp; omega
                  simp only [List.length_map, List.length_range] at hGe
                  rw [List.getElem?_eq_none (by simp; omega)]; trivial
            · simp only [hSc, Bool.false_eq_true, ↓reduceIte]; exact hScF32 s' i' lane
          | _ => exact ⟨hTy, hDom, hScF32⟩
      | constFloat b =>
        simp only [hp, instPayloadTypeOk, Bool.or_eq_true, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        rcases hPayOk with h | h
        · rw [h]; simp only [show (ScalarType.float32 == .float16) = false by decide, Bool.false_eq_true, ↓reduceIte]
          apply hSetVal; intro lane; cases lane <;> simp [h, List.getD, svalHasScalar]
        · rw [h]; simp only [beq_self_eq_true, ↓reduceIte]
          apply hSetVal; intro lane; cases lane <;> simp [h, List.getD, svalHasScalar]
      | constFloat4 x y z w =>
        simp only [hp, instPayloadTypeOk, Bool.or_eq_true, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        rcases hPayOk with h | h
        · rw [h]; simp only [show (ScalarType.float32 == .float16) = false by decide, Bool.false_eq_true, ↓reduceIte]
          apply hSetVal; intro lane; match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [h, List.getD, svalHasScalar]
        · rw [h]; simp only [beq_self_eq_true, ↓reduceIte]
          apply hSetVal; intro lane; match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [h, List.getD, svalHasScalar]
      | constInt w =>
        simp only [hp, instPayloadTypeOk, Bool.or_eq_true, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane; rcases hPayOk with h | h <;> rw [h] <;> cases lane <;> simp [List.getD, svalHasScalar]
      | constUInt w =>
        simp only [hp, instPayloadTypeOk, Bool.or_eq_true, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane; rcases hPayOk with h | h <;> rw [h] <;> cases lane <;> simp [List.getD, svalHasScalar]
      | constBool b =>
        simp only [hp, instPayloadTypeOk, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane; rw [hPayOk]; cases lane <;> simp [List.getD, svalHasScalar]
      | loadFunctionConstant fcId =>
        simp only [hp, instPayloadTypeOk, Bool.or_eq_true, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane; rcases hPayOk with h | h <;> rw [h] <;> cases lane <;> simp [List.getD, svalHasScalar]
      | loadConstBool idx =>
        simp only [hp, instPayloadTypeOk, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane; rw [hPayOk]; cases lane <;> simp [List.getD, svalHasScalar]
      | loadConstInt idx =>
        simp only [hp, instPayloadTypeOk, Bool.or_eq_true, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane
        simp only [List.getD, List.getElem?_map]
        cases (env.constFloat _)[lane]? with
        | none => simp [svalHasScalar]
        | some s => rcases hPayOk with h | h <;> rw [h] <;> cases s <;> simp [svalBitcastToI32, svalHasScalar]
      | loadScratch sid idxId =>
        simp only [hp, instPayloadTypeOk, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        cases (irSt.vals idxId).getD 0 .vUndef with
        | vI32 _ =>
          dsimp only; apply hSetVal; intro lane; rw [hPayOk]; exact hScF32 sid _ lane
        | _ =>
          dsimp only; apply hSetVal; intro lane; rw [hPayOk]
          match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
      | loadConstFloat idx relOpt =>
        simp only [hp, instPayloadTypeOk, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        have hCfAll : ∀ k l, svalHasScalar .float32 ((env.constFloat k).getD l .vUndef) := by
          intro k l; by_cases hl : l < 4
          · exact hCfF32 k l hl
          · simp [List.getD, List.getElem?_eq_none (by have := hCfLen k; omega : (env.constFloat k).length ≤ l), svalHasScalar]
        cases relOpt with
        | none =>
          by_cases hrt : (!m.toCfg.hasRuntimeConstWrites) = true
          · simp only [hrt, ↓reduceIte]
            cases hdF : lookupDefFloat m.toCfg.defFloats idx with
            | some dv =>
              dsimp only; apply hSetVal; intro lane; rw [hPayOk]
              unfold lookupDefFloat at hdF
              cases hfn : m.toCfg.defFloats.find? (fun e => e.1 == idx) with
              | none => simp only [hfn] at hdF; cases hdF
              | some p =>
                rcases p with ⟨_, x, y, z, w⟩
                simp only [hfn, Option.some.injEq] at hdF; subst hdF
                match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
            | none => dsimp only; apply hSetVal; intro lane; rw [hPayOk]; exact hCfAll _ lane
          · simp only [hrt, Bool.false_eq_true, ↓reduceIte]
            apply hSetVal; intro lane; rw [hPayOk]; exact hCfAll _ lane
        | some rId =>
          cases hG0 : (irSt.vals rId).getD 0 .vUndef with
          | vI32 rw =>
            simp only [List.getD] at hG0 ⊢; rw [hG0]
            by_cases hrt : (!m.toCfg.hasRuntimeConstWrites) = true
            · simp only [hrt, ↓reduceIte]
              apply hSetVal; intro lane; rw [hPayOk]
              have hOv : ∀ defs eff base, (∀ l, svalHasScalar .float32 (base.getD l .vUndef)) →
                  ∀ l, svalHasScalar .float32 ((applyDefFloatOverlays defs eff base).getD l .vUndef) := by
                intro defs eff; induction defs with
                | nil => intro base hb l; exact hb l
                | cons d rest ih =>
                  rcases d with ⟨k, x, y, z, w⟩; intro base hb l
                  simp only [applyDefFloatOverlays, List.foldl_cons]
                  apply ih; split
                  · intro j; match j with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
                  · exact hb
              exact hOv _ _ _ (hCfAll _) lane
            · simp only [hrt, Bool.false_eq_true, ↓reduceIte]
              apply hSetVal; intro lane; rw [hPayOk]; exact hCfAll _ lane
          | vBool _ | vF32 _ | vF16 _ | vUndef =>
            simp only [List.getD] at hG0 ⊢; rw [hG0]
            apply hSetVal; intro lane; rw [hPayOk]
            match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
      | loadInput iid =>
        simp only [hp, instPayloadTypeOk, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane; rw [hPayOk]
        unfold evalIrLoadInput
        cases hiI : m.toCfg.inputs[iid]? with
        | none => match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
        | some info =>
          dsimp only
          by_cases hRaw : m.toCfg.isRawBufferPull = true
          · simp only [hRaw, ↓reduceIte]
            by_cases hReg : (info.regIdx == 0) = true
            · simp only [hReg, ↓reduceIte]
              by_cases hR0 : (env.vertexId - env.vertexId / 3 * 3 == 0) = true
              · simp only [hR0, ↓reduceIte]; match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
              · simp only [hR0, Bool.false_eq_true, ↓reduceIte]
                by_cases hR1 : (env.vertexId - env.vertexId / 3 * 3 == 1) = true
                · simp only [hR1, ↓reduceIte]; match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
                · simp only [hR1, Bool.false_eq_true, ↓reduceIte]; match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
            · simp only [hReg, Bool.false_eq_true, ↓reduceIte]; match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
          · simp only [hRaw, Bool.false_eq_true, ↓reduceIte]
            by_cases hvsF : m.toCfg.isVs = false
            · simp only [hvsF, Bool.not_false, ↓reduceIte]
              have hIn := hInTyOk iid info hiI
              match hkt : info.kindTag with
              | 6 | 7 | 8 => match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
              | 1 =>
                match lane with
                | 0 =>
                  simp only [List.getD, List.getElem?_cons_zero, Option.getD_some, evalIrBinaryLane]
                  cases ((env.inputVal iid)[0]?).getD SVal.vUndef <;> simp [svalHasScalar]
                | 1 =>
                  simp only [List.getD, List.getElem?_cons_succ, List.getElem?_cons_zero, Option.getD_some, evalIrBinaryLane]
                  cases ((env.inputVal iid)[1]?).getD SVal.vUndef <;> simp [svalHasScalar]
                | 2 =>
                  simp only [List.getD, List.getElem?_cons_succ, List.getElem?_cons_zero, Option.getD_some, evalIrBinaryLane]
                  cases ((env.inputVal iid)[2]?).getD SVal.vUndef <;> simp [svalHasScalar]
                | 3 =>
                  simp only [List.getD, List.getElem?_cons_succ, List.getElem?_cons_zero, Option.getD_some, evalIrBinaryLane]
                  cases ((env.inputVal iid)[3]?).getD SVal.vUndef <;> simp [svalHasScalar]
                | _ + 4 => simp [List.getD, svalHasScalar]
              | 2 =>
                by_cases hsb : scalarBool (env.inputVal iid) 0 = true
                · simp only [hsb, ↓reduceIte]; match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
                · simp only [hsb, Bool.false_eq_true, ↓reduceIte]; match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
              | 5 =>
                by_cases hl4 : (info.ty.lanes == 4) = true
                · simp only [hl4, ↓reduceIte, List.getD, List.getElem?_replicate]
                  split
                  · have h0 := hIn 0; simp [irInputInfoScalar, airInputRoleScalar, hvsF, hkt] at h0
                    simpa [List.getD] using h0
                  · exact trivial
                · simp only [hl4, Bool.false_eq_true, ↓reduceIte]
                  have hL' := hIn lane; simp [irInputInfoScalar, airInputRoleScalar, hvsF, hkt] at hL'; exact hL'
              | 0 | 3 | 4 | _ + 9 =>
                have hL' := hIn lane; simp [irInputInfoScalar, airInputRoleScalar, hvsF, hkt] at hL'; exact hL'
            · have hvsT : m.toCfg.isVs = true := by cases h : m.toCfg.isVs <;> simp_all
              simp only [hvsT, Bool.not_true, Bool.false_eq_true, ↓reduceIte]
              have hIn := hInTyOk iid info hiI
              cases hdt : info.d3dType with
              | none => have hL' := hIn lane; simp [irInputInfoScalar, airInputRoleScalar, hvsT, hdt] at hL'; exact hL'
              | some dt =>
                match dt with
                | 5 | 7 | 16 =>
                  simp only [List.getD, List.getElem?_map]
                  cases (env.inputVal iid)[lane]? with
                  | none => trivial
                  | some s => cases s <;> simp [svalHasScalar]
                | 13 =>
                  cases (env.inputVal iid).getD 0 SVal.vUndef <;>
                    match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
                | 6 | 15 =>
                  match lane with
                  | 0 =>
                    simp only [List.getD, List.getElem?_cons_zero, Option.getD_some]
                    cases ((env.inputVal iid)[0]?).getD SVal.vUndef <;> simp [svalHasScalar]
                  | 1 =>
                    simp only [List.getD, List.getElem?_cons_succ, List.getElem?_cons_zero, Option.getD_some]
                    cases ((env.inputVal iid)[1]?).getD SVal.vUndef <;> simp [svalHasScalar]
                  | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
                | 14 =>
                  match lane with
                  | 0 =>
                    have h0 := hIn 0; simp [irInputInfoScalar, airInputRoleScalar, hvsT, hdt] at h0
                    simpa [List.getD] using h0
                  | 1 =>
                    have h1 := hIn 1; simp [irInputInfoScalar, airInputRoleScalar, hvsT, hdt] at h1
                    simpa [List.getD] using h1
                  | 2 =>
                    have h2 := hIn 2; simp [irInputInfoScalar, airInputRoleScalar, hvsT, hdt] at h2
                    simpa [List.getD] using h2
                  | 3 | _ + 4 => simp [List.getD, svalHasScalar]
                | 0 | 1 | 2 | 3 | 4 | 8 | 9 | 10 | 11 | 12 | _ + 17 =>
                  have hL' := hIn lane; simp [irInputInfoScalar, airInputRoleScalar, hvsT, hdt] at hL'; exact hL'
      | loadVertexStream stream off d3dType _ _ =>
        simp only [hp, instPayloadTypeOk, beq_iff_eq] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane; rw [hPayOk]
        unfold evalVertexStreamDecode
        have hF32V : ∀ s delta, svalHasScalar .float32 (env.vertexStreamLoad s delta 0) := by
          intro s delta; exact hVsTy s delta 0
        have hMulF : ∀ (s : SVal) k, svalHasScalar .float32 (match s with | .vF32 x => .vF32 (O.fbin .mul (mm == .fastMath) x k) | _ => .vUndef) := by
          intro s k; cases s <;> simp [svalHasScalar]
        have hClampS : ∀ (s : SVal), svalHasScalar .float32 (match s with | .vF32 x => .vF32 (O.fmax (O.fmin x bitsOneF32) bitsNegOneF32) | _ => .vUndef) := by
          intro s; cases s <;> simp [svalHasScalar]
        have hU8F : ∀ s delta, svalHasScalar .float32 (match env.vertexStreamLoad s delta 3 with | .vI32 w => .vF32 (O.uiToFp w) | _ => .vUndef) := by
          intro s delta; cases env.vertexStreamLoad s delta 3 <;> simp [svalHasScalar]
        have hI16F : ∀ s delta, svalHasScalar .float32 (match env.vertexStreamLoad s delta 4 with | .vI32 w => .vF32 (O.siToFp w) | _ => .vUndef) := by
          intro s delta; cases env.vertexStreamLoad s delta 4 <;> simp [svalHasScalar]
        have hU16F : ∀ s delta, svalHasScalar .float32 (match env.vertexStreamLoad s delta 4 with | .vI32 w => .vF32 (O.uiToFp w) | _ => .vUndef) := by
          intro s delta; cases env.vertexStreamLoad s delta 4 <;> simp [svalHasScalar]
        have hF16F : ∀ s delta, svalHasScalar .float32 (match env.vertexStreamLoad s delta 2 with | .vF16 h => .vF32 (O.fpExt h) | _ => .vUndef) := by
          intro s delta; cases env.vertexStreamLoad s delta 2 <;> simp [svalHasScalar]
        have hDec10 : ∀ s delta sh, svalHasScalar .float32
            (match env.vertexStreamLoad s delta 1 with
             | .vI32 w => match (SVal.vF32 (O.siToFp (evalAshr32 (w <<< sh) 22))) with
               | .vF32 x => match (SVal.vF32 (O.fbin .mul (mm == .fastMath) x bitsInv511F32)) with
                 | .vF32 y => .vF32 (O.fmax (O.fmin y bitsOneF32) bitsNegOneF32) | _ => .vUndef
               | _ => .vUndef
             | _ => .vUndef) := by
          intro s delta sh; cases env.vertexStreamLoad s delta 1 <;> simp [svalHasScalar]
        match d3dType with
        | 0 | 1 | 2 | 3 =>
          match lane with
          | 0 | 1 | 2 | 3 | _ + 4 =>
            simp only [List.getD, List.getElem?_cons_zero, List.getElem?_cons_succ, List.getElem?_nil, Option.getD_some, Option.getD_none]
            first | exact hF32V _ _ | simp [svalHasScalar]
        | 4 | 8 =>
          match lane with
          | 0 | 1 | 2 | 3 =>
            simp only [List.getD, List.getElem?_cons_zero, List.getElem?_cons_succ, Option.getD_some]
            split <;> simp [svalHasScalar]
          | _ + 4 => simp [List.getD, svalHasScalar]
        | 5 =>
          match lane with
          | 0 | 1 | 2 | 3 | _ + 4 =>
            simp only [List.getD, List.getElem?_cons_zero, List.getElem?_cons_succ, List.getElem?_nil, Option.getD_some, Option.getD_none]
            first | exact hU8F _ _ | simp [svalHasScalar]
        | 6 | 7 =>
          match lane with
          | 0 | 1 | 2 | 3 | _ + 4 =>
            simp only [List.getD, List.getElem?_cons_zero, List.getElem?_cons_succ, List.getElem?_nil, Option.getD_some, Option.getD_none]
            first | exact hI16F _ _ | simp [svalHasScalar]
        | 9 | 10 =>
          match lane with
          | 0 | 1 | 2 | 3 =>
            simp only [List.getD, List.getElem?_cons_zero, List.getElem?_cons_succ, Option.getD_some]
            first | exact hClampS _ | simp [svalHasScalar]
          | _ + 4 => simp [List.getD, svalHasScalar]
        | 11 | 12 =>
          match lane with
          | 0 | 1 | 2 | 3 =>
            simp only [List.getD, List.getElem?_cons_zero, List.getElem?_cons_succ, Option.getD_some]
            first | (split <;> simp [svalHasScalar]) | simp [svalHasScalar]
          | _ + 4 => simp [List.getD, svalHasScalar]
        | 15 | 16 =>
          match lane with
          | 0 | 1 | 2 | 3 | _ + 4 =>
            simp only [List.getD, List.getElem?_cons_zero, List.getElem?_cons_succ, List.getElem?_nil, Option.getD_some, Option.getD_none]
            first | exact hF16F _ _ | simp [svalHasScalar]
        | 13 =>
          have h13 : ∀ (s : SVal) (l : Nat), svalHasScalar .float32
              ((match s with
                | .vI32 w => [SVal.vF32 (O.uiToFp (w &&& 0x3ff)), SVal.vF32 (O.uiToFp ((w >>> 10) &&& 0x3ff)),
                              SVal.vF32 (O.uiToFp ((w >>> 20) &&& 0x3ff)), SVal.vF32 bitsOneF32]
                | _ => [SVal.vUndef, SVal.vUndef, SVal.vUndef, SVal.vF32 bitsOneF32]).getD l .vUndef) := by
            intro s l
            cases s <;> match l with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
          exact h13 _ lane
        | 14 =>
          match lane with
          | 0 | 1 | 2 =>
            simp only [List.getD, List.getElem?_cons_zero, List.getElem?_cons_succ, Option.getD_some]
            exact hDec10 _ _ _
          | 3 | _ + 4 => simp [List.getD, svalHasScalar]
        | _ + 17 => match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
      | loadRuntimeUniform src field idx =>
        simp only [hp, instPayloadTypeOk] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        cases field <;> simp only [runtimeUniformFieldScalar] at hPayOk ⊢
        all_goals (
          apply hSetVal; intro lane
          apply svalHasScalar_compat hPayOk
          have hR : ∀ slot l, svalHasScalar .float32 ((env.runtimeUniform src slot).getD l .vUndef) := by
            intro slot l; by_cases hl : l < 4
            · exact hRuF32 src slot l hl
            · simp [List.getD, List.getElem?_eq_none (by have := hRuLen src slot; omega : (env.runtimeUniform src slot).length ≤ l), svalHasScalar]
          first
          | exact hR _ lane
          | (match lane with
             | 0 | 1 | 2 | 3 | _ + 4 =>
               simp only [List.getD, List.getElem?_cons_zero, List.getElem?_cons_succ, List.getElem?_nil, Option.getD_some, Option.getD_none]
               first
               | exact hR _ _
               | exact trivial
               | (exact (show ∀ s, svalHasScalar .int32 (svalBitcastToI32 s) by intro s; cases s <;> exact trivial) _)))
      | unaryOp op src =>
        simp only [hp, instPayloadTypeOk] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane
        apply svalHasScalar_map_getD
        intro s hSv
        cases op with
        | castF32ToF16 =>
          rw [eq_of_beq hPayOk]; cases s <;> simp [evalIrUnaryLane, svalHasScalar]
        | floatToInt =>
          rcases (by simpa [Bool.or_eq_true, beq_iff_eq] using hPayOk : inst.ty.scalar = .int32 ∨ inst.ty.scalar = .uint32) with h | h <;>
            (rw [h]; cases s <;> simp [evalIrUnaryLane, svalHasScalar])
        | not =>
          rw [eq_of_beq hPayOk]; cases s <;> simp [evalIrUnaryLane, svalHasScalar]
        | rcp | rsq | log2 =>
          rw [eq_of_beq hPayOk]
          cases s with
          | vF32 _ => simp only [evalIrUnaryLane]; split <;> simp [svalHasScalar]
          | _ => simp [evalIrUnaryLane, svalHasScalar]
        | neg | abs | saturate =>
          simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hPayOk
          simp only [show (UnaryKind.neg == .castF16ToF32) = false by decide,
                     show (UnaryKind.neg == .castF32ToF16) = false by decide,
                     show (UnaryKind.abs == .castF16ToF32) = false by decide,
                     show (UnaryKind.abs == .castF32ToF16) = false by decide,
                     show (UnaryKind.saturate == .castF16ToF32) = false by decide,
                     show (UnaryKind.saturate == .castF32ToF16) = false by decide,
                     Bool.false_eq_true, ↓reduceIte] at hSv
          rcases hPayOk with hT | ⟨hT, hSt⟩
          · rw [hT] at hSv ⊢
            simp only [show (ScalarType.float32 == .float16) = false by decide,
                       Bool.false_eq_true, ↓reduceIte] at hSv
            have hR : svalHasScalar (postF32 (irScalarOf m src)) s := by
              have hRd0 := hRd src lane
              simp only [List.getD, Option.map_map, Function.comp_def] at hSv hRd0
              cases hM : m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with
              | none => simp only [hM] at hSv hRd0; rw [hSv] at hRd0; exact hRd0
              | some st => cases st <;> (simp only [hM] at hSv hRd0; rw [hSv] at hRd0; exact hRd0)
            have hNot := svalHasScalar_not_vF16 hR
            cases s with
            | vF16 x => exact absurd rfl (hNot x)
            | vBool _ | vI32 _ | vF32 _ | vUndef => simp [evalIrUnaryLane, svalHasScalar]
          · rw [hT] at hSv ⊢
            simp only [beq_self_eq_true, ↓reduceIte] at hSv
            have hR := hRaw src lane; rw [List.getD, hSv, Option.getD_some, hSt] at hR
            cases s <;> simp [evalIrUnaryLane, svalHasScalar] at hR ⊢
        | castF16ToF32 | sqrt | exp2 | exp | frc | sin | cos | floor | round | sgn | ddx | ddy | intToFloat =>
          rw [eq_of_beq hPayOk]; cases s <;> simp [evalIrUnaryLane, svalHasScalar]
      | binaryOp op lhs rhs =>
        simp only [hp, instPayloadTypeOk] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        match op with
        | .dp2 =>
          dsimp only; apply hSetVal; intro lane; simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hPayOk
          cases lane with
          | zero =>
            rcases hPayOk with hT | ⟨⟨hT, hL16⟩, _⟩
            · simp only [hT, List.getD, List.getElem?_cons_zero, Option.getD_some]
              exact svalHasScalar_fdot2_f32 O (svalHasScalar_not_vF16 (hRd lhs 0))
            · simp only [hT, beq_self_eq_true, ↓reduceIte, List.getD, List.getElem?_cons_zero, Option.getD_some]
              exact svalHasScalar_fdot2_f16 O (by simpa [hL16] using hRaw lhs 0)
          | succ _ => simp [List.getD, svalHasScalar]
        | .dp3 =>
          dsimp only; apply hSetVal; intro lane; simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hPayOk
          cases lane with
          | zero =>
            rcases hPayOk with hT | ⟨⟨hT, hL16⟩, _⟩
            · simp only [hT, List.getD, List.getElem?_cons_zero, Option.getD_some]
              exact svalHasScalar_fdot3_f32 O (svalHasScalar_not_vF16 (hRd lhs 0))
            · simp only [hT, beq_self_eq_true, ↓reduceIte, List.getD, List.getElem?_cons_zero, Option.getD_some]
              exact svalHasScalar_fdot3_f16 O (by simpa [hL16] using hRaw lhs 0)
          | succ _ => simp [List.getD, svalHasScalar]
        | .dp4 =>
          dsimp only; apply hSetVal; intro lane; simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hPayOk
          cases lane with
          | zero =>
            rcases hPayOk with hT | ⟨⟨hT, hL16⟩, _⟩
            · simp only [hT, List.getD, List.getElem?_cons_zero, Option.getD_some]
              exact svalHasScalar_fdot4_f32 O (svalHasScalar_not_vF16 (hRd lhs 0))
            · simp only [hT, beq_self_eq_true, ↓reduceIte, List.getD, List.getElem?_cons_zero, Option.getD_some]
              exact svalHasScalar_fdot4_f16 O (by simpa [hL16] using hRaw lhs 0)
          | succ _ => simp [List.getD, svalHasScalar]
        | .crs =>
          dsimp only; apply hSetVal; intro lane; simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hPayOk
          rcases hPayOk with hT | ⟨⟨hT, _⟩, _⟩ <;> simp only [hT, ↓reduceIte, beq_self_eq_true] <;>
            match lane with
            | 0 | 1 | 2 => first | exact svalHasScalar_fbinS O .sub _ _ _ | exact svalHasScalar_fbin16S O .sub _ _ _
            | 3 | _ + 4 => simp [List.getD, svalHasScalar]
        | .div | .min | .max | .pow | .slt | .sge | .eq | .ne | .gt | .ge | .lt | .le
        | .bitAnd | .shr | .add | .sub | .mul | .and | .or =>
          dsimp only; apply hSetVal; intro lane
          exact evalIrBinaryZip_hasScalar O mm m irSt.vals inst _ lhs rhs lane (by decide) hTy hDom hPayOk
      | ternaryOp op aId bId cId =>
        simp only [hp, instPayloadTypeOk] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        match op with
        | .dp2Add =>
          dsimp only; apply hSetVal; intro lane
          simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hPayOk
          rcases hPayOk with hT | ⟨⟨⟨hT, _⟩, _⟩, _⟩ <;> simp only [hT] <;>
            match lane with
            | 0 => first | exact svalHasScalar_fbinS O .add _ _ _ | exact svalHasScalar_fbin16S O .add _ _ _
            | _ + 1 => simp [List.getD, svalHasScalar]
        | .mad =>
          dsimp only; apply hSetVal; intro lane
          simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hPayOk
          rcases hPayOk with hT | ⟨⟨⟨hT, hA16⟩, _⟩, _⟩
          · rw [hT]; simp only [show (ScalarType.float32 == .float16) = false by decide, Bool.false_eq_true, ↓reduceIte]
            exact svalHasScalar_zipWith3_f32_of_notF16
              (fun x y z hx => svalHasScalar_evalIrTernaryLane_f32 O mm .mad (Or.inl rfl) x y z hx) _ _ _ lane
              (fun j => svalHasScalar_not_vF16 (hRd aId j))
          · rw [hT]; simp only [beq_self_eq_true, ↓reduceIte]
            exact svalHasScalar_zipWith3_of_a
              (fun x y z hx => svalHasScalar_evalIrTernaryLane_f16 O mm .mad (Or.inl rfl) x y z hx) _ _ _ lane
              (fun j => by have h := hRaw aId j; rw [hA16] at h; exact h)
        | .lrp =>
          dsimp only; apply hSetVal; intro lane
          simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at hPayOk
          rcases hPayOk with hT | ⟨⟨⟨hT, hA16⟩, _⟩, _⟩
          · rw [hT]; simp only [show (ScalarType.float32 == .float16) = false by decide, Bool.false_eq_true, ↓reduceIte]
            exact svalHasScalar_zipWith3_f32_of_notF16
              (fun x y z hx => svalHasScalar_evalIrTernaryLane_f32 O mm .lrp (Or.inr rfl) x y z hx) _ _ _ lane
              (fun j => svalHasScalar_not_vF16 (hRd aId j))
          · rw [hT]; simp only [beq_self_eq_true, ↓reduceIte]
            exact svalHasScalar_zipWith3_of_a
              (fun x y z hx => svalHasScalar_evalIrTernaryLane_f16 O mm .lrp (Or.inr rfl) x y z hx) _ _ _ lane
              (fun j => by have h := hRaw aId j; rw [hA16] at h; exact h)
        | .cmp =>
          dsimp only; apply hSetVal; intro lane
          simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq, bne_iff_ne] at hPayOk
          have hCmpElem : ∀ (t : ScalarType) (x y z : SVal), svalHasScalar t y → svalHasScalar t z →
              svalHasScalar t (evalIrTernaryLane O mm .cmp x y z) := fun t x y z hy hz => by
            cases x with
            | vF16 xf => simp only [evalIrTernaryLane]; by_cases hC' : O.fcmp16 .oge xf bitsZeroF16 = true <;> simp [hC', hy, hz]
            | vF32 xf => simp only [evalIrTernaryLane]; by_cases hC' : O.fcmp .oge xf bitsZeroF32 = true <;> simp [hC', hy, hz]
            | _ => simp [evalIrTernaryLane, svalHasScalar]
          rcases hPayOk with ⟨⟨⟨hT, _⟩, hB16⟩, hC16⟩ | ⟨⟨hNot16, hB⟩, hC⟩
          · rw [hT]; simp only [beq_self_eq_true, ↓reduceIte]
            exact svalHasScalar_zipWith3 (hCmpElem .float16) _ _ _ lane
              (fun j => by have h := hRaw bId j; rw [hB16] at h; exact h)
              (fun j => by have h := hRaw cId j; rw [hC16] at h; exact h)
          · simp only [beq_false_of_ne hNot16, Bool.false_eq_true, ↓reduceIte]
            exact svalHasScalar_zipWith3 (hCmpElem inst.ty.scalar) _ _ _ lane
              (fun j => svalHasScalar_compat hB (hRd bId j))
              (fun j => svalHasScalar_compat hC (hRd cId j))
        | .cnd =>
          dsimp only; apply hSetVal; intro lane
          simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq, bne_iff_ne] at hPayOk
          have hCndElem : ∀ (t : ScalarType) (x y z : SVal), svalHasScalar t y → svalHasScalar t z →
              svalHasScalar t (evalIrTernaryLane O mm .cnd x y z) := fun t x y z hy hz => by
            cases x with
            | vF16 xf => simp only [evalIrTernaryLane]; by_cases hC' : O.fcmp16 .ogt xf bitsHalfF16 = true <;> simp [hC', hy, hz]
            | vF32 xf => simp only [evalIrTernaryLane]; by_cases hC' : O.fcmp .ogt xf bitsHalfF32 = true <;> simp [hC', hy, hz]
            | _ => simp [evalIrTernaryLane, svalHasScalar]
          rcases hPayOk with ⟨⟨⟨hT, _⟩, hB16⟩, hC16⟩ | ⟨⟨hNot16, hB⟩, hC⟩
          · rw [hT]; simp only [beq_self_eq_true, ↓reduceIte]
            exact svalHasScalar_zipWith3 (hCndElem .float16) _ _ _ lane
              (fun j => by have h := hRaw bId j; rw [hB16] at h; exact h)
              (fun j => by have h := hRaw cId j; rw [hC16] at h; exact h)
          · simp only [beq_false_of_ne hNot16, Bool.false_eq_true, ↓reduceIte]
            exact svalHasScalar_zipWith3 (hCndElem inst.ty.scalar) _ _ _ lane
              (fun j => svalHasScalar_compat hB (hRd bId j))
              (fun j => svalHasScalar_compat hC (hRd cId j))
        | .select =>
          simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq, bne_iff_ne] at hPayOk
          have hBY : ∀ j, svalHasScalar inst.ty.scalar
              ((if inst.ty.scalar == .float16 then irSt.vals bId
                else match (m.insts[bId]?.map (·.ty)).map ValueType.scalar with
                     | some .float16 => (irSt.vals bId).map (toF32 O)
                     | _ => irSt.vals bId).getD j .vUndef) := by
            intro j
            rcases hPayOk with ⟨⟨hT, hB16⟩, _⟩ | ⟨⟨hNot16, hB⟩, _⟩
            · rw [hT]; simp only [beq_self_eq_true, ↓reduceIte]
              have h := hRaw bId j; rw [hB16] at h; exact h
            · simp only [beq_false_of_ne hNot16, Bool.false_eq_true, ↓reduceIte]
              exact svalHasScalar_compat hB (hRd bId j)
          have hCZ : ∀ j, svalHasScalar inst.ty.scalar
              ((if inst.ty.scalar == .float16 then irSt.vals cId
                else match (m.insts[cId]?.map (·.ty)).map ValueType.scalar with
                     | some .float16 => (irSt.vals cId).map (toF32 O)
                     | _ => irSt.vals cId).getD j .vUndef) := by
            intro j
            rcases hPayOk with ⟨⟨hT, _⟩, hC16⟩ | ⟨⟨hNot16, _⟩, hC⟩
            · rw [hT]; simp only [beq_self_eq_true, ↓reduceIte]
              have h := hRaw cId j; rw [hC16] at h; exact h
            · simp only [beq_false_of_ne hNot16, Bool.false_eq_true, ↓reduceIte]
              exact svalHasScalar_compat hC (hRd cId j)
          dsimp only
          by_cases h1 : ((irSt.vals aId).length == 1) = true
          · simp only [h1, ↓reduceIte]
            cases (irSt.vals aId).getD 0 SVal.vUndef with
            | vBool b =>
              cases b
              · dsimp only; apply hSetVal; intro lane; exact hCZ lane
              · dsimp only; apply hSetVal; intro lane; exact hBY lane
            | vI32 _ | vF32 _ | vF16 _ | vUndef =>
              apply hSetVal; intro lane
              have hRep : ∀ (n l : Nat), svalHasScalar inst.ty.scalar ((List.replicate n SVal.vUndef).getD l SVal.vUndef) := by
                intro n l; by_cases h : l < n <;>
                  simp only [List.getD, List.getElem?_replicate, h, ↓reduceIte, Option.getD_some, Option.getD_none] <;>
                  cases inst.ty.scalar <;> trivial
              exact hRep _ lane
          · simp only [h1, Bool.false_eq_true, ↓reduceIte]
            apply hSetVal; intro lane
            exact svalHasScalar_zipWith3
              (fun x y z hy hz => by
                cases x with
                | vBool b => cases b <;> simp [evalIrTernaryLane, hy, hz]
                | _ => simp [evalIrTernaryLane, svalHasScalar])
              _ _ _ lane hBY hCZ
      | swizzle src l0 l1 l2 l3 outLanes =>
        have hRaw := svalHasScalar_getD_raw m irSt.vals hTy hDom
        simp only [hp, instPayloadTypeOk] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        by_cases h16 : (inst.ty.scalar == .float16) = true
        · have h16Eq : inst.ty.scalar = .float16 := eq_of_beq h16
          simp only [h16Eq, beq_self_eq_true, ↓reduceIte] at hPayOk ⊢
          have hSv : ∀ k, svalHasScalar .float16 ((irSt.vals src).getD k .vUndef) := by
            intro k; simpa [eq_of_beq hPayOk] using hRaw src k
          by_cases h1 : ((irSt.vals src).length == 1) = true
          · simp only [h1, ↓reduceIte]
            apply hSetVal; intro lane; rw [h16Eq]; simp only [List.getD, List.getElem?_replicate]
            by_cases hlt : lane < outLanes
            · simp only [hlt, ↓reduceIte, Option.getD_some]; simpa only [List.getD] using hSv 0
            · simp only [hlt, ↓reduceIte, Option.getD_none, svalHasScalar]
          · simp only [h1, Bool.false_eq_true, ↓reduceIte]
            apply hSetVal; intro lane; rw [h16Eq]; simp only [List.getD, List.getElem?_map]
            cases ([l0, l1, l2, l3].take outLanes)[lane]? with
            | none => simp only [Option.map_none, Option.getD_none, svalHasScalar]
            | some k => simp only [Option.map_some, Option.getD_some]; simpa only [List.getD] using hSv k
        · simp only [h16, Bool.false_eq_true, ↓reduceIte] at hPayOk ⊢
          simp only [Option.map_map, Function.comp_def] at hRd ⊢
          have hSv : ∀ k, svalHasScalar inst.ty.scalar
              ((match m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with
                | some .float16 => (irSt.vals src).map (toF32 O)
                | _ => irSt.vals src).getD k .vUndef) :=
            fun k => svalHasScalar_compat hPayOk (hRd src k)
          cases hT : m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with
          | none =>
            simp only [hT] at hSv ⊢
            by_cases h1 : ((irSt.vals src).length == 1) = true
            · simp only [h1, ↓reduceIte]
              apply hSetVal; intro lane
              simp only [List.getD, List.getElem?_replicate]
              by_cases hlt : lane < outLanes
              · simp only [hlt, ↓reduceIte, Option.getD_some]
                simpa only [List.getD] using hSv 0
              · simp only [hlt, ↓reduceIte, Option.getD_none, svalHasScalar]
            · simp only [h1, Bool.false_eq_true, ↓reduceIte]
              apply hSetVal; intro lane
              simp only [List.getD, List.getElem?_map]
              cases ([l0, l1, l2, l3].take outLanes)[lane]? with
              | none => simp only [Option.map_none, Option.getD_none, svalHasScalar]
              | some k => simp only [Option.map_some, Option.getD_some]; simpa only [List.getD] using hSv k
          | some s =>
            cases s with
            | float16 =>
              simp only [hT] at hSv ⊢
              by_cases h1 : (((irSt.vals src).map (toF32 O)).length == 1) = true
              · simp only [h1, ↓reduceIte]
                apply hSetVal; intro lane
                simp only [List.getD, List.getElem?_replicate]
                by_cases hlt : lane < outLanes
                · simp only [hlt, ↓reduceIte, Option.getD_some]
                  simpa only [List.getD] using hSv 0
                · simp only [hlt, ↓reduceIte, Option.getD_none, svalHasScalar]
              · simp only [h1, Bool.false_eq_true, ↓reduceIte]
                apply hSetVal; intro lane
                simp only [List.getD, List.getElem?_map]
                cases ([l0, l1, l2, l3].take outLanes)[lane]? with
                | none => simp only [Option.map_none, Option.getD_none, svalHasScalar]
                | some k => simp only [Option.map_some, Option.getD_some]; simpa only [List.getD, List.getElem?_map] using hSv k
            | float32 | int32 | uint32 | bool | void =>
              simp only [hT] at hSv ⊢
              by_cases h1 : ((irSt.vals src).length == 1) = true
              · simp only [h1, ↓reduceIte]
                apply hSetVal; intro lane
                simp only [List.getD, List.getElem?_replicate]
                by_cases hlt : lane < outLanes
                · simp only [hlt, ↓reduceIte, Option.getD_some]
                  simpa only [List.getD] using hSv 0
                · simp only [hlt, ↓reduceIte, Option.getD_none, svalHasScalar]
              · simp only [h1, Bool.false_eq_true, ↓reduceIte]
                apply hSetVal; intro lane
                simp only [List.getD, List.getElem?_map]
                cases ([l0, l1, l2, l3].take outLanes)[lane]? with
                | none => simp only [Option.map_none, Option.getD_none, svalHasScalar]
                | some k => simp only [Option.map_some, Option.getD_some]; simpa only [List.getD, List.getElem?_map] using hSv k
      | extractLane src k =>
        have hRaw := svalHasScalar_getD_raw m irSt.vals hTy hDom
        simp only [hp, instPayloadTypeOk] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane
        by_cases h16 : (inst.ty.scalar == .float16) = true
        · have h16Eq : inst.ty.scalar = .float16 := eq_of_beq h16
          simp only [h16Eq, beq_self_eq_true, ↓reduceIte] at hPayOk ⊢
          cases lane with
          | zero => simpa [eq_of_beq hPayOk] using hRaw src k
          | succ _ => simp [List.getD, svalHasScalar]
        · simp only [h16, Bool.false_eq_true, ↓reduceIte] at hPayOk ⊢
          cases lane with
          | zero => exact svalHasScalar_compat hPayOk (hRd src k)
          | succ _ => simp [List.getD, svalHasScalar]
      | constructVec e0 e1 e2 e3 cnt =>
        have hRaw := svalHasScalar_getD_raw m irSt.vals hTy hDom
        simp only [hp, instPayloadTypeOk] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane
        simp only [List.getD, List.getElem?_map]
        cases hE : ([e0, e1, e2, e3].take cnt)[lane]? with
        | none => trivial
        | some e =>
          have hP := List.all_eq_true.mp hPayOk e (List.mem_of_getElem? hE)
          by_cases h16 : (inst.ty.scalar == .float16) = true
          · have h16Eq : inst.ty.scalar = .float16 := eq_of_beq h16
            simp only [h16Eq, beq_self_eq_true, ↓reduceIte] at hP ⊢
            simpa [eq_of_beq hP] using hRaw e 0
          · simp only [h16, Bool.false_eq_true, ↓reduceIte] at hP ⊢
            exact svalHasScalar_compat hP (hRd e 0)
      | writeMaskMerge baseId valId mask =>
        have hRaw := svalHasScalar_getD_raw m irSt.vals hTy hDom
        simp only [hp, instPayloadTypeOk] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]
        apply hSetVal; intro lane
        unfold writeMaskMergeVec
        simp only [List.getD, List.getElem?_map]
        cases (List.range 4)[lane]? with
        | none => simp only [Option.map_none, Option.getD_none, svalHasScalar]
        | some c =>
          simp only [Option.map_some, Option.getD_some]
          by_cases h16 : (inst.ty.scalar == .float16) = true
          · have h16Eq : inst.ty.scalar = .float16 := eq_of_beq h16
            simp only [h16Eq, beq_self_eq_true, ↓reduceIte, Bool.and_eq_true] at hPayOk ⊢
            by_cases hm : (mask &&& (1 <<< c) != 0) = true
            · simp only [hm, ↓reduceIte]; simpa [eq_of_beq hPayOk.2] using hRaw valId c
            · simp only [hm, Bool.false_eq_true, ↓reduceIte]; simpa [eq_of_beq hPayOk.1] using hRaw baseId c
          · simp only [h16, Bool.false_eq_true, ↓reduceIte, Bool.and_eq_true] at hPayOk ⊢
            simp only [Option.map_map, Function.comp_def] at hRd ⊢
            by_cases hm : (mask &&& (1 <<< c) != 0) = true
            · simp only [hm, ↓reduceIte]
              cases hT : m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
              | none => simpa only [hT, List.getD] using svalHasScalar_compat hPayOk.2 (hRd valId c)
              | some s => cases s <;> simpa only [hT, List.getD] using svalHasScalar_compat hPayOk.2 (hRd valId c)
            · simp only [hm, Bool.false_eq_true, ↓reduceIte]
              cases hT : m.insts[baseId]?.map (fun x : IrInst => x.ty.scalar) with
              | none => simpa only [hT, List.getD] using svalHasScalar_compat hPayOk.1 (hRd baseId c)
              | some s => cases s <;> simpa only [hT, List.getD] using svalHasScalar_compat hPayOk.1 (hRd baseId c)
      | sampleTex sid kind coordId biasOpt ddxOpt ddyOpt proj flip2D =>
        simp only [hp, instPayloadTypeOk] at hPayOk ⊢; unfold evalIrInstNonPhi; simp only [hp]; unfold evalIrSampleVal
        cases hs : m.samplers[sid]? with
        | none =>
          simp only [IrModule.toCfg, hs, beq_iff_eq] at hPayOk ⊢
          apply hSetVal; intro lane; rw [hPayOk]
          match lane with | 0 | 1 | 2 | 3 | _ + 4 => simp [List.getD, svalHasScalar]
        | some sd =>
          cases hf : sd.fusedTileSlot with
          | some slot =>
            simp only [IrModule.toCfg, hs, hf, Option.isSome_some, ↓reduceIte, Bool.or_eq_true, beq_iff_eq] at hPayOk ⊢
            apply hSetVal; intro lane
            have hT : ∀ l, svalHasScalar .float32 ((env.tileColor slot).getD l .vUndef) := by
              intro l; by_cases hl : l < 4
              · exact hTcF32 slot l hl
              · simp [List.getD, List.getElem?_eq_none (by have := hTcLen slot; omega : (env.tileColor slot).length ≤ l), svalHasScalar]
            rcases hPayOk with h32 | h16
            · simp only [h32]
              exact hT lane
            · simp only [h16, ↓reduceIte, List.getD, List.getElem?_map]
              cases (env.tileColor slot)[lane]? with | none => trivial | some s => cases s <;> simp [toF16, svalHasScalar]
          | none =>
            simp only [hs, hf, Option.isSome_none, Bool.false_eq_true, ↓reduceIte] at hPayOk
            simp only [IrModule.toCfg, hs, hf]
            by_cases hHalfColor : (sd.isHalf && !sd.isDepth && !sd.isShadow && !(kind == .fetch4 && sd.texType == .twoD)) = true
            · simp only [hHalfColor, ↓reduceIte, Bool.or_eq_true, beq_iff_eq] at hPayOk
              simp only [Bool.and_eq_true, Bool.not_eq_true'] at hHalfColor
              rcases hHalfColor with ⟨⟨⟨hHfT, hDF⟩, hShF⟩, hF4⟩
              have hSmpF16 : ∀ k, k.isHalf = true → ∀ l, svalHasScalar .float16 ((O.sampleTex k).getD l .vUndef) := by
                intro k hk l; simpa [hk] using hSmpTy k l
              have hMapF16 : ∀ k l, svalHasScalar .float32 (((O.sampleTex k).map (sampleHalfToF32 O)).getD l .vUndef) := by
                intro k l; simp only [List.getD, List.getElem?_map]
                cases (O.sampleTex k)[l]? with | none => exact trivial | some s => cases s <;> simp [sampleHalfToF32, svalHasScalar]
              simp only [hF4, hShF, hDF, Bool.false_eq_true, ↓reduceIte]
              by_cases hGr : (kind == .grad) = true
              · simp only [hGr, ↓reduceIte]
                apply hSetVal; intro lane
                rcases hPayOk with h32 | h16
                · rw [h32]; simp only [hHfT, show (ScalarType.float32 == .float16) = false by decide, Bool.false_eq_true, ↓reduceIte]
                  exact hMapF16 _ lane
                · rw [h16]; simp only [hHfT, beq_self_eq_true, ↓reduceIte]
                  exact hSmpF16 _ rfl lane
              · simp only [hGr, Bool.false_eq_true, ↓reduceIte]
                apply hSetVal; intro lane
                rcases hPayOk with h32 | h16
                · rw [h32]; simp only [hHfT, show (ScalarType.float32 == .float16) = false by decide, Bool.false_eq_true, ↓reduceIte]
                  exact hMapF16 _ lane
                · rw [h16]; simp only [hHfT, beq_self_eq_true, ↓reduceIte]
                  exact hSmpF16 _ rfl lane
            · simp only [hHalfColor, Bool.false_eq_true, ↓reduceIte, Bool.and_eq_true, beq_iff_eq] at hPayOk
              rcases hPayOk with ⟨hNotDH, hT32⟩
              have hSmpF32 : ∀ k, k.isHalf = false → ∀ l, svalHasScalar .float32 ((O.sampleTex k).getD l .vUndef) := by
                intro k hk l; simpa [hk] using hSmpTy k l
              have hMapF16 : ∀ k l, svalHasScalar .float32 (((O.sampleTex k).map (sampleHalfToF32 O)).getD l .vUndef) := by
                intro k l; simp only [List.getD, List.getElem?_map]
                cases (O.sampleTex k)[l]? with | none => exact trivial | some s => cases s <;> simp [sampleHalfToF32, svalHasScalar]
              by_cases hF4 : (kind == .fetch4 && sd.texType == .twoD) = true
              · simp only [hF4, ↓reduceIte]
                apply hSetVal; intro lane; rw [hT32]
                match lane with
                | 0 | 1 | 2 | 3 =>
                  simp only [List.getD, List.getElem?_cons_zero, List.getElem?_cons_succ, Option.getD_some]
                  exact hSmpF32 _ rfl _
                | _ + 4 => simp [List.getD, svalHasScalar]
              · simp only [hF4, Bool.false_eq_true, ↓reduceIte]
                by_cases hSh : sd.isShadow = true
                · simp only [hSh, ↓reduceIte]
                  apply hSetVal; intro lane; rw [hT32]
                  by_cases hlt : lane < 4 <;> simp only [List.getD, List.getElem?_replicate, hlt, ↓reduceIte, Option.getD_some, Option.getD_none, svalHasScalar]
                  exact hSmpF32 _ rfl 0
                · simp only [hSh, Bool.false_eq_true, ↓reduceIte]
                  by_cases hGr : (kind == .grad) = true
                  · simp only [hGr, ↓reduceIte]
                    cases hD : sd.isDepth
                    · simp only [Bool.false_eq_true, ↓reduceIte]
                      cases hHf : sd.isHalf
                      · simp only [Bool.false_eq_true, ↓reduceIte]
                        apply hSetVal; intro lane; rw [hT32]; exact hSmpF32 _ rfl lane
                      · simp only [↓reduceIte]
                        apply hSetVal; intro lane; rw [hT32, show (ScalarType.float32 == .float16) = false by decide]; exact hMapF16 _ lane
                    · simp only [↓reduceIte]
                      have hHf : sd.isHalf = false := by cases h : sd.isHalf <;> simp_all
                      apply hSetVal; intro lane; rw [hT32]
                      by_cases hlt : lane < 4 <;> simp only [List.getD, List.getElem?_replicate, hlt, ↓reduceIte, Option.getD_some, Option.getD_none, svalHasScalar]
                      exact hSmpF32 _ hHf 0
                  · simp only [hGr, Bool.false_eq_true, ↓reduceIte]
                    cases hD : sd.isDepth
                    · simp only [Bool.false_eq_true, ↓reduceIte]
                      cases hHf : sd.isHalf
                      · simp only [Bool.false_eq_true, ↓reduceIte]
                        apply hSetVal; intro lane; rw [hT32]; exact hSmpF32 _ rfl lane
                      · simp only [↓reduceIte]
                        apply hSetVal; intro lane; rw [hT32, show (ScalarType.float32 == .float16) = false by decide]; exact hMapF16 _ lane
                    · simp only [↓reduceIte]
                      have hHf : sd.isHalf = false := by cases h : sd.isHalf <;> simp_all
                      apply hSetVal; intro lane; rw [hT32]
                      by_cases hlt : lane < 4 <;> simp only [List.getD, List.getElem?_replicate, hlt, ↓reduceIte, Option.getD_some, Option.getD_none, svalHasScalar]
                      exact hSmpF32 _ hHf 0

-- ============================================================================
-- General List / Lookup / Well-Formedness Helpers
-- ============================================================================

private theorem evalSymS_zipWith_2 (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (fS : SymS → SymS → SymS) (fV : SVal → SVal → SVal)
    (hF : ∀ x y, evalSymS O mm env irE hist (fS x y) =
      fV (evalSymS O mm env irE hist x) (evalSymS O mm env irE hist y)) :
    ∀ (xs ys : List SymS),
      evalSymV O mm env irE hist (List.zipWith fS xs ys) =
      List.zipWith fV (evalSymV O mm env irE hist xs) (evalSymV O mm env irE hist ys)
  | [], _ => rfl
  | _ :: _, [] => rfl
  | x :: xr, y :: yr => by
    simp only [List.zipWith_cons_cons, evalSymV, List.map_cons, hF x y]
    exact congrArg (List.cons _) (evalSymS_zipWith_2 O mm env irE hist fS fV hF xr yr)

private theorem evalSymS_zipWith_3 (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (fS : SymS → SymS → SymS → SymS) (fV : SVal → SVal → SVal → SVal)
    (hF : ∀ x y z, evalSymS O mm env irE hist (fS x y z) =
      fV (evalSymS O mm env irE hist x) (evalSymS O mm env irE hist y) (evalSymS O mm env irE hist z)) :
    ∀ (xs ys zs : List SymS),
      evalSymV O mm env irE hist (symZipWith3 fS xs ys zs) =
      zipWith3 fV (evalSymV O mm env irE hist xs) (evalSymV O mm env irE hist ys)
        (evalSymV O mm env irE hist zs)
  | [], _, _ => rfl
  | _ :: _, [], _ => rfl
  | _ :: _, _ :: _, [] => rfl
  | x :: xr, y :: yr, z :: zr => by
    simp only [symZipWith3, zipWith3, evalSymV, List.map_cons, hF x y z]
    exact congrArg (List.cons _) (evalSymS_zipWith_3 O mm env irE hist fS fV hF xr yr zr)

private theorem evalSymV_take (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (xs : SymV) (n : Nat) :
    evalSymV O mm env irE hist (xs.take n) = (evalSymV O mm env irE hist xs).take n := by
  simp [evalSymV, List.map_take]

private theorem evalSymV_drop (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (xs : SymV) (n : Nat) :
    evalSymV O mm env irE hist (xs.drop n) = (evalSymV O mm env irE hist xs).drop n := by
  simp [evalSymV, List.map_drop]

private theorem evalSymV_set (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (xs : SymV) (i : Nat) (x : SymS) :
    evalSymV O mm env irE hist (xs.set i x) =
      (evalSymV O mm env irE hist xs).set i (evalSymS O mm env irE hist x) := by
  simp [evalSymV, List.map_set]

theorem symIrLookup_sound (vals : List (Nat × SymV)) (id : Nat) (sv : SymV)
    (h : symIrLookup vals id = some sv) : (id, sv) ∈ vals := by
  unfold symIrLookup at h
  cases hf : vals.find? (fun e => e.1 == id) with
  | none => simp [hf] at h
  | some p =>
    simp only [hf, Option.map_some, Option.some.injEq] at h
    have hm := List.mem_of_find?_eq_some hf
    have heq := List.find?_some hf
    simp only [beq_iff_eq] at heq
    cases p; dsimp only at heq h; subst heq; subst h; exact hm

theorem symAirLookup_sound (vals : List (Nat × SymVal)) (id : Nat) (sv : SymVal)
    (h : symAirLookup? vals id = some sv) : (id, sv) ∈ vals := by
  unfold symAirLookup? at h
  cases hf : vals.find? (fun e => e.1 == id) with
  | none => simp [hf] at h
  | some p =>
    simp only [hf, Option.map_some, Option.some.injEq] at h
    have hm := List.mem_of_find?_eq_some hf
    have heq := List.find?_some hf
    simp only [beq_iff_eq] at heq
    cases p; dsimp only at heq h; subst heq; subst h; exact hm

theorem symIrLookup_set_cases (vals : List (Nat × SymV)) (k j : Nat) (v sv : SymV)
    (h : symIrLookup (symIrSet vals k v) j = some sv) :
    (j = k ∧ sv = v) ∨ (j ≠ k ∧ symIrLookup vals j = some sv) := by
  by_cases hjk : j = k
  · subst hjk; rw [symIrLookup_set_self] at h; exact Or.inl ⟨rfl, (Option.some.inj h).symm⟩
  · rw [symIrLookup_set_ne vals k j v hjk] at h; exact Or.inr ⟨hjk, h⟩

theorem symAirLookup_set_cases (vals : List (Nat × SymVal)) (k j : Nat) (v sv : SymVal)
    (h : symAirLookup? (symAirSet vals k v) j = some sv) :
    (j = k ∧ sv = v) ∨ (j ≠ k ∧ symAirLookup? vals j = some sv) := by
  by_cases hjk : j = k
  · subst hjk; rw [symAirLookup_set_self] at h; exact Or.inl ⟨rfl, (Option.some.inj h).symm⟩
  · rw [symAirLookup_set_ne vals k j v hjk] at h; exact Or.inr ⟨hjk, h⟩

private theorem vec4_eta {xs : VecVal} (h : xs.length = 4) :
    [xs.getD 0 .vUndef, xs.getD 1 .vUndef, xs.getD 2 .vUndef, xs.getD 3 .vUndef] = xs := by
  apply List.ext_getElem
  · simp [h]
  · intro i h1 h2
    match i with
    | 0 | 1 | 2 | 3 => simp [List.getD, List.getElem?_eq_getElem h2]
    | _ + 4 => simp only [List.length_cons, List.length_nil] at h1; omega

private theorem symSWf_leaf {maxVer : Nat} (l : SymLeaf) : symSWf maxVer (.leaf l) := trivial

private theorem symSWf_getD {maxVer : Nat} {xs : SymV} (hw : symVWf maxVer xs) (i : Nat) :
    symSWf maxVer (xs.getD i sUndef) := by
  rcases getD_mem_or_default xs i sUndef with h | h
  · rw [h]; trivial
  · exact hw _ h

private theorem symVWf_take {maxVer : Nat} {xs : SymV} (hw : symVWf maxVer xs) (n : Nat) :
    symVWf maxVer (xs.take n) :=
  fun s hs => hw s (List.mem_of_mem_take hs)

private theorem symVWf_drop {maxVer : Nat} {xs : SymV} (hw : symVWf maxVer xs) (n : Nat) :
    symVWf maxVer (xs.drop n) :=
  fun s hs => hw s (List.mem_of_mem_drop hs)

private theorem symVWf_set {maxVer : Nat} {xs : SymV} (hw : symVWf maxVer xs)
    (i : Nat) {x : SymS} (hx : symSWf maxVer x) : symVWf maxVer (xs.set i x) := by
  intro s hs
  rcases List.mem_or_eq_of_mem_set hs with h | rfl
  · exact hw s h
  · exact hx

private theorem symSWf_symBitcastToI32 {maxVer : Nat} {s : SymS} (hw : symSWf maxVer s) :
    symSWf maxVer (symBitcastToI32 s) := by
  cases s with
  | leaf l => cases l <;> trivial
  | _ => exact hw

private theorem symSWf_symBitcastToF32 {maxVer : Nat} {s : SymS} (hw : symSWf maxVer s) :
    symSWf maxVer (symBitcastToF32 s) := by
  cases s with
  | leaf l => cases l <;> trivial
  | _ => exact hw

private theorem symSWf_symIbin {maxVer : Nat} {op : IntBinOp} {a b : SymS}
    (ha : symSWf maxVer a) (hb : symSWf maxVer b) : symSWf maxVer (symIbin op a b) := by
  cases a with
  | leaf la =>
    cases la <;> try exact ⟨ha, hb⟩
    cases b with
    | leaf lb => cases lb <;> trivial
    | _ => exact ⟨ha, hb⟩
  | _ => exact ⟨ha, hb⟩

private theorem symSWf_symAddOffset {maxVer : Nat} {base off : SymS}
    (hb : symSWf maxVer base) (ho : symSWf maxVer off) : symSWf maxVer (symAddOffset base off) := by
  unfold symAddOffset
  split
  · exact ho
  · exact symSWf_symIbin hb ho

private theorem symSWf_symIcmp {maxVer : Nat} {p : IcmpPred} {a b : SymS}
    (ha : symSWf maxVer a) (hb : symSWf maxVer b) : symSWf maxVer (symIcmp p a b) := by
  cases a with
  | leaf la =>
    cases la <;> try exact ⟨ha, hb⟩
    cases b with
    | leaf lb => cases lb <;> trivial
    | _ => exact ⟨ha, hb⟩
  | _ => exact ⟨ha, hb⟩

private theorem symSWf_mkFsub {maxVer : Nat} {fm : Bool} {a b : SymS}
    (ha : symSWf maxVer a) (hb : symSWf maxVer b) : symSWf maxVer (mkFsub fm a b) := by
  unfold mkFsub; split
  · exact hb
  · exact ⟨ha, hb⟩

private theorem symSWf_mkFsub16 {maxVer : Nat} {fm : Bool} {a b : SymS}
    (ha : symSWf maxVer a) (hb : symSWf maxVer b) : symSWf maxVer (mkFsub16 fm a b) := by
  unfold mkFsub16; split
  · exact hb
  · exact ⟨ha, hb⟩

private theorem symSWf_mkFma16 {maxVer : Nat} {mm : MathMode} {a b c : SymS}
    (ha : symSWf maxVer a) (hb : symSWf maxVer b) (hc : symSWf maxVer c) :
    symSWf maxVer (mkFma16 mm a b c) := by
  unfold mkFma16
  cases a with
  | bin op bx cx =>
    cases op with
    | fbin16 fop fm =>
      cases fop <;> try exact ⟨ha, hb, hc⟩
      dsimp only; split
      · exact ⟨hb, ha.1, hc⟩
      · exact ⟨ha, hb, hc⟩
    | _ => exact ⟨ha, hb, hc⟩
  | un op cx =>
    cases op <;> try exact ⟨ha, hb, hc⟩
    dsimp only; split
    · exact ⟨hb, trivial, hc⟩
    · exact ⟨ha, hb, hc⟩
  | _ => exact ⟨ha, hb, hc⟩

private theorem symSWf_mkFdiv {maxVer : Nat} {mm : MathMode} {vlk : Nat → Nat → Nat} {fm : Bool}
    {a b : SymS} (ha : symSWf maxVer a) (hb : symSWf maxVer b) :
    symSWf maxVer (mkFdiv mm vlk fm a b) := by
  unfold mkFdiv; split
  · exact hb
  · exact ⟨ha, hb⟩

private theorem symSWf_mkFma {maxVer : Nat} {mm : MathMode} {a b c : SymS}
    (ha : symSWf maxVer a) (hb : symSWf maxVer b) (hc : symSWf maxVer c) :
    symSWf maxVer (mkFma mm a b c) := by
  unfold mkFma
  cases a with
  | bin op bx cx =>
    cases op with
    | fbin fop fm =>
      cases fop <;> try exact ⟨ha, hb, hc⟩
      dsimp only; split
      · exact ⟨hb, ha.1, hc⟩
      · exact ⟨ha, hb, hc⟩
    | _ => exact ⟨ha, hb, hc⟩
  | un op cx =>
    cases op <;> try exact ⟨ha, hb, hc⟩
    dsimp only; split
    · exact ⟨hb, trivial, hc⟩
    · exact ⟨ha, hb, hc⟩
  | _ => exact ⟨ha, hb, hc⟩

private theorem symSWf_mkSqrt {maxVer : Nat} {a : SymS} (ha : symSWf maxVer a) :
    symSWf maxVer (mkSqrt a) := by
  unfold mkSqrt
  cases a with
  | un op x =>
    cases op <;> try exact ha
    exact ⟨ha, trivial⟩
  | _ => exact ha

private theorem symSWf_mkRsq {maxVer : Nat} {a : SymS} (ha : symSWf maxVer a) :
    symSWf maxVer (mkRsq a) := by
  unfold mkRsq
  cases a with
  | un op x =>
    cases op <;> try exact ha
    exact ⟨ha, trivial⟩
  | _ => exact ha

private theorem symSWf_mkRsqVlk {maxVer : Nat} {mm : MathMode} {vlk : Nat → Nat → Nat} {a : SymS}
    (ha : symSWf maxVer a) : symSWf maxVer (mkRsqVlk mm vlk a) := by
  unfold mkRsqVlk
  cases a with
  | un op x =>
    cases op <;> try (dsimp only; split <;> exact ha)
    exact ⟨ha, trivial⟩
  | _ => dsimp only; split <;> exact ha

private theorem symSWf_mkFminVlk {maxVer : Nat} {mm : MathMode} {vlk : Nat → Nat → Nat}
    {a b : SymS} (ha : symSWf maxVer a) (hb : symSWf maxVer b) :
    symSWf maxVer (mkFminVlk mm vlk a b) := by
  unfold mkFminVlk
  cases a with
  | un op s =>
    cases op with
    | frsq =>
      cases b with
      | leaf l =>
        cases l with
        | f32 _ =>
          dsimp only
          split
          · exact ha
          · exact ⟨ha, hb⟩
        | _ => exact ⟨ha, hb⟩
      | _ => exact ⟨ha, hb⟩
    | _ => exact ⟨ha, hb⟩
  | bin bop x e =>
    cases bop with
    | pow =>
      cases e with
      | leaf le =>
        cases le with
        | f32 _ =>
          cases b with
          | leaf lb =>
            cases lb with
            | f32 _ =>
              dsimp only
              split
              · exact ha.1
              · exact ⟨ha, hb⟩
            | _ => exact ⟨ha, hb⟩
          | _ => exact ⟨ha, hb⟩
        | _ => exact ⟨ha, hb⟩
      | _ => exact ⟨ha, hb⟩
    | _ => exact ⟨ha, hb⟩
  | _ => exact ⟨ha, hb⟩

private theorem symVWf_zipWith_fminVlk {maxVer : Nat} {mm : MathMode} {vlk : Nat → Nat → Nat}
    {xs ys : List SymS} (hx : symVWf maxVer xs) (hy : symVWf maxVer ys) :
    symVWf maxVer (List.zipWith (mkFminVlk mm vlk) xs ys) := by
  induction xs generalizing ys with
  | nil => intro s hs; simp at hs
  | cons x xs ih =>
    cases ys with
    | nil => intro s hs; simp at hs
    | cons y ys =>
      intro s hs; simp only [List.zipWith_cons_cons, List.mem_cons] at hs
      rcases hs with rfl | hmem
      · exact symSWf_mkFminVlk (hx x (by simp)) (hy y (by simp))
      · exact ih (fun t ht => hx t (by simp [ht])) (fun t ht => hy t (by simp [ht])) s hmem

private theorem symSWf_mkLog2Vlk {maxVer : Nat} {mm : MathMode} {vlk : Nat → Nat → Nat} {a : SymS}
    (ha : symSWf maxVer a) : symSWf maxVer (mkLog2Vlk mm vlk a) := by
  unfold mkLog2Vlk; split <;> exact ha

private theorem symSWf_mkFmul {maxVer : Nat} {mm : MathMode} {fm : Bool} {a b : SymS}
    (ha : symSWf maxVer a) (hb : symSWf maxVer b) :
    symSWf maxVer (mkFmul mm fm a b) := by
  unfold mkFmul
  split
  · split
    · split
      · exact ⟨ha.1.1, trivial⟩
      · exact ⟨ha, hb⟩
    · exact ⟨ha, hb⟩
  · exact ⟨ha, hb⟩

private theorem symSWf_mkFround {maxVer : Nat} {a : SymS} (ha : symSWf maxVer a) :
    symSWf maxVer (mkFround a) := by
  unfold mkFround
  cases a with
  | un op x => cases op <;> exact ha
  | _ => exact ha

private theorem symSWf_mkFpToSi {maxVer : Nat} {a : SymS} (ha : symSWf maxVer a) :
    symSWf maxVer (mkFpToSi a) := by
  unfold mkFpToSi
  cases a with
  | un op inner =>
    cases op <;> try exact ha
    dsimp only
    cases hm : matchFxcTrunc? inner with
    | none => exact ha
    | some x =>
      rcases matchFxcTrunc?_sound hm with ⟨fm, swapFma, swapAdd, hInner⟩
      subst hInner
      cases swapFma <;> cases swapAdd
      · exact ha.2.2.1
      · exact ha.2.2.2
      · exact ha.2.2.1
      · exact ha.2.2.2
  | _ => exact ha

private theorem symSWf_canonPowNonZero {maxVer : Nat} {mm : MathMode} {a : SymS} {k : F32Bits}
    (ha : symSWf maxVer a) : symSWf maxVer (canonPowNonZero mm a k) := by
  unfold canonPowNonZero; split
  · exact ⟨ha, trivial⟩
  · exact ⟨trivial, ha⟩

private theorem symSWf_mkExp2 {maxVer : Nat} {mm : MathMode} {a : SymS} (ha : symSWf maxVer a) :
    symSWf maxVer (mkExp2 mm a) := by
  unfold mkExp2
  cases a with
  | bin op lhs rhs =>
    cases op with
    | fbin fop fm =>
      cases fop <;> try exact ha
      cases rhs with
      | leaf rl =>
        cases rl with
        | f32 k =>
          dsimp only; split
          · exact ha.1
          · exact ha
        | _ => exact ha
      | un uOp baseA =>
        cases uOp <;> try exact ha
        cases lhs with
        | leaf ll =>
          cases ll with
          | f32 k =>
            dsimp only; split
            · exact symSWf_canonPowNonZero ha.2
            · exact ha
          | _ => exact ha
        | _ => exact ha
      | _ => exact ha
    | _ => exact ha
  | _ => exact ha

private theorem symSWf_mkExp2Vlk {maxVer : Nat} {mm : MathMode} {vlk : Nat → Nat → Nat} {a : SymS}
    (ha : symSWf maxVer a) : symSWf maxVer (mkExp2Vlk mm vlk a) := by
  unfold mkExp2Vlk
  cases a with
  | bin op lhs rhs =>
    cases op with
    | fbin fop fm =>
      cases fop <;> try exact symSWf_mkExp2 ha
      cases lhs with
      | leaf ll =>
        cases ll with
        | f32 k =>
          cases rhs with
          | un uOp baseA =>
            cases uOp <;> try exact symSWf_mkExp2 ha
            dsimp only; split
            · exact symSWf_canonPowNonZero ha.2
            · exact symSWf_mkExp2 ha
          | _ => exact symSWf_mkExp2 ha
        | _ => exact symSWf_mkExp2 ha
      | _ => exact symSWf_mkExp2 ha
    | _ => exact symSWf_mkExp2 ha
  | _ => exact symSWf_mkExp2 ha

private theorem symSWf_mkBoolXor {maxVer : Nat} {a b : SymS}
    (ha : symSWf maxVer a) (hb : symSWf maxVer b) : symSWf maxVer (mkBoolXor a b) := by
  unfold mkBoolXor; split
  · exact ha
  · exact ⟨ha, hb⟩

private theorem symSWf_mkSelect {maxVer : Nat} {mm : MathMode} {c t f : SymS}
    (hc : symSWf maxVer c) (ht : symSWf maxVer t) (hf : symSWf maxVer f) :
    symSWf maxVer (mkSelect mm c t f) := by
  unfold mkSelect
  repeat (first
    | exact ⟨hc, ht, hf⟩
    | exact ⟨hc.1, hc.2⟩
    | exact ⟨hc.1, ht, hf⟩
    | exact ⟨hf.2, hc.1⟩
    | exact ⟨hf.1, hc.1⟩
    | exact hc.1
    | exact hc
    | exact ht
    | exact hf
    | (split <;> (try dsimp only [symSWf] at hc ht hf ⊢)))

private theorem symSWf_mkSelectPowVlk {maxVer : Nat} {mm : MathMode} {vlk : Nat → Nat → Nat}
    {c t f : SymS} (hc : symSWf maxVer c) (ht : symSWf maxVer t) (hf : symSWf maxVer f) :
    symSWf maxVer (mkSelectPowVlk mm vlk c t f) := by
  unfold mkSelectPowVlk
  split
  · split
    · exact ⟨hf.2, hc.1⟩
    · exact symSWf_mkSelect hc ht hf
  · split
    · split
      · split
        · split
          · split
            · exact hc.1
            · exact symSWf_mkSelect hc ht hf
          · exact symSWf_mkSelect hc ht hf
        · exact symSWf_mkSelect hc ht hf
      · exact symSWf_mkSelect hc ht hf
    · exact symSWf_mkSelect hc ht hf
  · exact symSWf_mkSelect hc ht hf

private theorem symSWf_symSelectValPowVlk {maxVer : Nat} {mm : MathMode} {vlk : Nat → Nat → Nat}
    {c t f : SymS} (hc : symSWf maxVer c) (ht : symSWf maxVer t) (hf : symSWf maxVer f) :
    symSWf maxVer (symSelectValPowVlk mm vlk c t f) := by
  unfold symSelectValPowVlk
  cases c with
  | leaf l =>
    cases l with
    | bool b => cases b <;> assumption
    | _ => exact symSWf_mkSelectPowVlk hc ht hf
  | _ => exact symSWf_mkSelectPowVlk hc ht hf

private theorem symSWf_symSelectVal {maxVer : Nat} {mm : MathMode} {c t f : SymS}
    (hc : symSWf maxVer c) (ht : symSWf maxVer t) (hf : symSWf maxVer f) :
    symSWf maxVer (symSelectVal mm c t f) := by
  unfold symSelectVal
  cases c with
  | leaf l =>
    cases l with
    | bool b => cases b <;> assumption
    | _ => exact symSWf_mkSelect hc ht hf
  | _ => exact symSWf_mkSelect hc ht hf

private theorem symSWf_symClampI32 {maxVer : Nat} {mm : MathMode} {val lo hi : SymS}
    (hv : symSWf maxVer val) (hl : symSWf maxVer lo) (hh : symSWf maxVer hi) :
    symSWf maxVer (symClampI32 mm val lo hi) :=
  symSWf_symSelectVal (symSWf_symIcmp (symSWf_symSelectVal (symSWf_symIcmp hv hl) hl hv) hh)
    hh (symSWf_symSelectVal (symSWf_symIcmp hv hl) hl hv)

private theorem symSWf_mkSampleSym {maxVer sid : Nat} {kind : SampleKind} {tt : TexType}
    {isD isSh isHf : Bool} {coord : SymV} {biasOpt : Option SymS}
    {ddxOpt ddyOpt : Option SymV} {lane : Nat} {sRefOpt : Option SymS}
    (hc : symVWf maxVer coord)
    (hb : ∀ b, biasOpt = some b → symSWf maxVer b)
    (hr : ∀ r, sRefOpt = some r → symSWf maxVer r)
    (hx : ∀ dx, ddxOpt = some dx → symVWf maxVer dx)
    (hy : ∀ dy, ddyOpt = some dy → symVWf maxVer dy) :
    symSWf maxVer (mkSampleSym sid kind tt isD isSh isHf coord biasOpt ddxOpt ddyOpt lane sRefOpt) := by
  unfold mkSampleSym symSWf
  have h1 := symSWf_getD hc 0
  have h2 := symSWf_getD hc 1
  have h3 := symSWf_getD hc 2
  have h4 := symSWf_getD hc 3
  have hbWf : symSWf maxVer (match biasOpt with | some b => (true, b) | none => (false, sUndef)).2 := by
    cases biasOpt with | none => trivial | some b => exact hb b rfl
  have hrWf : symSWf maxVer (match sRefOpt with | some r => (true, r) | none => (false, sUndef)).2 := by
    cases sRefOpt with | none => trivial | some r => exact hr r rfl
  cases ddxOpt with
  | none =>
    exact ⟨h1, h2, h3, h4, hbWf, hrWf, trivial, trivial, trivial, trivial, trivial, trivial⟩
  | some dx =>
    cases ddyOpt with
    | none =>
      exact ⟨h1, h2, h3, h4, hbWf, hrWf, trivial, trivial, trivial, trivial, trivial, trivial⟩
    | some dy =>
      exact ⟨h1, h2, h3, h4, hbWf, hrWf,
        symSWf_getD (hx dx rfl) 0, symSWf_getD (hx dx rfl) 1, symSWf_getD (hx dx rfl) 2,
        symSWf_getD (hy dy rfl) 0, symSWf_getD (hy dy rfl) 1, symSWf_getD (hy dy rfl) 2⟩

private theorem symVWf_symWriteMaskMerge {maxVer : Nat} {base val : SymV} {mask : Nat}
    (hb : symVWf maxVer base) (hv : symVWf maxVer val) :
    symVWf maxVer (symWriteMaskMerge base val mask) := by
  intro s hs
  simp only [symWriteMaskMerge, List.mem_map] at hs
  rcases hs with ⟨c, _, rfl⟩
  split <;> first | exact symSWf_getD hv c | exact symSWf_getD hb c

private theorem symVWf_symApplyDefOverlays {maxVer : Nat} {mm : MathMode}
    (defs : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits)) {effIdx : SymS}
    (hEff : symSWf maxVer effIdx) :
    ∀ {base : SymV}, symVWf maxVer base → symVWf maxVer (symApplyDefOverlays mm defs effIdx base) := by
  induction defs with
  | nil => intro base hb; exact hb
  | cons d rest ih =>
    rcases d with ⟨k, x, y, z, w⟩
    intro base hb
    simp only [symApplyDefOverlays, List.foldl_cons]
    apply ih
    intro s hs
    simp only [List.mem_map] at hs
    rcases hs with ⟨c, _, rfl⟩
    apply symSWf_symSelectVal (symSWf_symIcmp hEff (symSWf_leaf _))
    · exact symSWf_getD (by intro t ht; simp at ht; rcases ht with rfl | rfl | rfl | rfl <;> trivial) c
    · exact symSWf_getD hb c

private theorem symSWf_symRawStreamBase {maxVer : Nat} {mm : MathMode} {cfg : IrModuleCfg} {stream : Nat} :
    symSWf maxVer (symRawStreamBase mm cfg stream) := by
  unfold symRawStreamBase symExtractU32
  have hdv : ∀ slot lane, symSWf maxVer (((List.range 4).map fun c =>
      SymS.leaf (.runtimeUniform .drawVolatile slot c)).getD lane sUndef) := by
    intro slot lane
    exact symSWf_getD (fun s hs => by simp at hs; rcases hs with ⟨c, _, rfl⟩; trivial) lane
  have h0 := symSWf_symBitcastToI32 (hdv 0 0)
  have h1 := symSWf_symBitcastToI32 (hdv 0 1)
  have h2 := symSWf_symBitcastToI32 (hdv 0 2)
  have hZero : symSWf maxVer (sI32 0) := trivial
  have hOne : symSWf maxVer (sI32 1) := trivial
  have hDef : symSWf maxVer (sI32 (UInt32.ofNat cfg.vertexDefaultStride)) := trivial
  have hVid : symSWf maxVer (.leaf .vertexId) := trivial
  have hIid : symSWf maxVer (.leaf .instanceId) := trivial
  have hStr : symSWf maxVer (sI32 (UInt32.ofNat (cfg.vertexStreamStrides.getD stream 0))) := trivial
  have hAddV := symSWf_symIbin (op := .add) hVid h0
  have hvIdx := symSWf_symSelectVal (mm := mm) (symSWf_symIcmp (p := .slt) hAddV hZero) hZero hAddV
  dsimp only
  split
  · exact symSWf_symIbin (op := .add) h1 (symSWf_symIbin (op := .mul) hvIdx
      (symSWf_symSelectVal (mm := mm) (symSWf_symIcmp (p := .ne) h2 hZero) h2 hDef))
  · have hd := symSWf_symBitcastToI32 (hdv (1 + (stream >>> 2)) (stream &&& 3))
    have hNe := symSWf_symIcmp (p := .ne) hd hZero
    exact symSWf_symIbin (op := .mul)
      (symSWf_symSelectVal (mm := mm) hNe
        (symSWf_symIbin (op := .udiv) hIid (symSWf_symSelectVal (mm := mm) hNe hd hOne)) hvIdx)
      hStr

private theorem symVWf_symVertexStreamDecode {maxVer : Nat} {mm : MathMode} {cfg : IrModuleCfg}
    {stream offsetBytes d3dType : Nat} :
    symVWf maxVer (symVertexStreamDecode mm cfg stream offsetBytes d3dType) := by
  unfold symVertexStreamDecode
  have hA0 : symSWf maxVer (symIbin .add (symRawStreamBase mm cfg stream)
      (sI32 (UInt32.ofNat offsetBytes))) :=
    symSWf_symIbin symSWf_symRawStreamBase (symSWf_leaf _)
  have hAN : ∀ delta, symSWf maxVer (symIbin .add (symIbin .add (symRawStreamBase mm cfg stream)
      (sI32 (UInt32.ofNat offsetBytes))) (sI32 delta)) :=
    fun _ => symSWf_symIbin hA0 (symSWf_leaf _)
  have hA : ∀ (c : Prop) [Decidable c] delta, symSWf maxVer
      (if c then
        symIbin .add (symRawStreamBase mm cfg stream) (sI32 (UInt32.ofNat offsetBytes))
      else
        symIbin .add (symIbin .add (symRawStreamBase mm cfg stream)
          (sI32 (UInt32.ofNat offsetBytes))) (sI32 delta)) := by
    intro _ _ delta
    split
    · exact hA0
    · exact hAN delta
  match d3dType with
  | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 | 16 | _ + 17 =>
    intro s hs
    simp only [List.mem_cons, List.not_mem_nil, or_false] at hs
    rcases hs with rfl | rfl | rfl | rfl <;>
      repeat (first | exact trivial | exact hA _ _ | exact symSWf_symIbin (hA _ _) (symSWf_leaf _) | exact symSWf_symIbin (symSWf_symIbin (hA _ _) (symSWf_leaf _)) (symSWf_leaf _) | constructor)

private theorem symVWf_symLoadInput {maxVer : Nat} {mm : MathMode} {cfg : IrModuleCfg} {iid : Nat} :
    symVWf maxVer (symLoadInput mm cfg iid) := by
  unfold symLoadInput
  cases hi : cfg.inputs[iid]? with
  | none => intro s hs; simp at hs; rcases hs with rfl | rfl | rfl | rfl <;> trivial
  | some info =>
    dsimp only
    by_cases hraw : cfg.isRawBufferPull = true
    · simp only [hraw, ↓reduceIte]
      by_cases hreg : (info.regIdx == 0) = true
      · simp only [hreg, ↓reduceIte]
        intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨c, _, rfl⟩
        have hrem := symSWf_symIbin (op := .sub) (maxVer := maxVer) (a := .leaf .vertexId)
          (b := symIbin .mul (symIbin .udiv (.leaf .vertexId) (sI32 3)) (sI32 3))
          (symSWf_leaf _) (symSWf_symIbin (symSWf_symIbin (symSWf_leaf _) (symSWf_leaf _)) (symSWf_leaf _))
        exact symSWf_symSelectVal (symSWf_symIcmp hrem (symSWf_leaf _))
          (symSWf_getD (by intro t ht; simp at ht; rcases ht with rfl | rfl | rfl | rfl <;> trivial) c)
          (symSWf_symSelectVal (symSWf_symIcmp hrem (symSWf_leaf _))
            (symSWf_getD (by intro t ht; simp at ht; rcases ht with rfl | rfl | rfl | rfl <;> trivial) c)
            (symSWf_getD (by intro t ht; simp at ht; rcases ht with rfl | rfl | rfl | rfl <;> trivial) c))
      · simp only [hreg, Bool.false_eq_true, ↓reduceIte]
        intro s hs; simp at hs; rcases hs with rfl | rfl | rfl | rfl <;> trivial
    · simp only [hraw, Bool.false_eq_true, ↓reduceIte]
      by_cases hvs : (!cfg.isVs) = true
      · simp only [hvs, ↓reduceIte]
        match info.kindTag with
        | 6 | 7 | 8 => intro s hs; simp at hs; rcases hs with rfl | rfl | rfl | rfl <;> trivial
        | 1 => intro s hs; simp at hs; rcases hs with rfl | rfl | rfl | rfl <;> exact ⟨trivial, trivial⟩
        | 2 =>
          intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨c, _, rfl⟩
          exact symSWf_symSelectVal (symSWf_leaf _)
            (symSWf_getD (by intro t ht; simp at ht; rcases ht with rfl | rfl | rfl | rfl <;> trivial) c)
            (symSWf_getD (by intro t ht; simp at ht; rcases ht with rfl | rfl | rfl | rfl <;> trivial) c)
        | 5 =>
          by_cases h4 : (info.ty.lanes == 4) = true
          · simp only [h4, ↓reduceIte]; intro s hs; simp only [List.mem_replicate] at hs; rcases hs with ⟨_, rfl⟩; trivial
          · simp only [h4, Bool.false_eq_true, ↓reduceIte]; intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨c, _, rfl⟩; trivial
        | 0 | 3 | 4 | _ + 9 =>
          intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨c, _, rfl⟩; trivial
      · simp only [hvs, Bool.false_eq_true, ↓reduceIte]
        match info.d3dType with
        | some 5 | some 7 | some 16 =>
          intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨c, _, rfl⟩; trivial
        | some 13 =>
          intro s hs; simp at hs; rcases hs with rfl | rfl | rfl | rfl <;>
            first | trivial | exact symSWf_symIbin (symSWf_leaf _) (symSWf_leaf _)
                  | exact symSWf_symIbin (symSWf_symIbin (symSWf_leaf _) (symSWf_leaf _)) (symSWf_leaf _)
        | some 6 | some 15 | some 14 =>
          intro s hs; simp at hs; rcases hs with rfl | rfl | rfl | rfl <;> trivial
        | none | some 0 | some 1 | some 2 | some 3 | some 4 | some 8
        | some 9 | some 10 | some 11 | some 12 | some (_ + 17) =>
          intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨c, _, rfl⟩; trivial

private theorem symVWf_symLoadRuntimeUniform {maxVer : Nat} (src : RuntimeUniformSource)
    (field : RuntimeUniformField) (idx : Nat) :
    symVWf maxVer (symLoadRuntimeUniform src field idx) := by
  have hF4 : symVWf maxVer ((List.range 4).map fun c =>
      SymS.leaf (.runtimeUniform src (field.f4Index idx) c)) :=
    fun s hs => by simp at hs; rcases hs with ⟨c, _, rfl⟩; trivial
  cases field <;> intro s hs <;> simp only [symLoadRuntimeUniform, List.mem_cons, List.not_mem_nil, or_false] at hs
  all_goals first
    | exact hF4 s hs
    | (rcases hs with rfl | rfl | rfl | rfl <;> first
        | exact trivial
        | exact symSWf_getD hF4 _
        | exact symSWf_symBitcastToI32 (symSWf_getD hF4 _))

theorem symValWf_symAirParam {maxVer : Nat} (role : AirParamRole) :
    symValWf maxVer (symAirParam role) := by
  cases role with
  | input _ _ _ _ =>
    intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨_, _, rfl⟩; trivial
  | tileColor _ =>
    intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨_, _, rfl⟩; trivial
  | vertexId | instanceId =>
    intro s hs; simp at hs; subst hs; trivial
  | rawStream _ | constBuf | constBank _ | runtimeUniform _ | texture _ _ _ _ _ | sampler _ => trivial

private theorem symVWf_zipWith_bin {maxVer : Nat} {op : SymBinaryOp} {xs ys : SymV}
    (hx : symVWf maxVer xs) (hy : symVWf maxVer ys) :
    symVWf maxVer (List.zipWith (.bin op) xs ys) := by
  intro s hs; rcases mem_zipWith_of_mem hs with ⟨a, ha, b, hb, rfl⟩
  exact ⟨hx a ha, hy b hb⟩

private theorem symVWf_zipWith3_fma {maxVer : Nat} {mm : MathMode} :
    ∀ {xs ys zs : SymV}, symVWf maxVer xs → symVWf maxVer ys → symVWf maxVer zs →
      symVWf maxVer (symZipWith3 (mkFma mm) xs ys zs)
  | [], _, _, _, _, _ => fun _ h => by simp [symZipWith3] at h
  | _ :: _, [], _, _, _, _ => fun _ h => by simp [symZipWith3] at h
  | _ :: _, _ :: _, [], _, _, _ => fun _ h => by simp [symZipWith3] at h
  | x :: xr, y :: yr, z :: zr, hx, hy, hz => by
    intro s hs; simp only [symZipWith3, List.mem_cons] at hs
    rcases hs with rfl | hrest
    · exact symSWf_mkFma (hx x (by simp)) (hy y (by simp)) (hz z (by simp))
    · exact symVWf_zipWith3_fma (fun t ht => hx t (by simp [ht])) (fun t ht => hy t (by simp [ht])) (fun t ht => hz t (by simp [ht])) s hrest

private theorem symVWf_zipWith3_fma16 {maxVer : Nat} {mm : MathMode} :
    ∀ {xs ys zs : SymV}, symVWf maxVer xs → symVWf maxVer ys → symVWf maxVer zs →
      symVWf maxVer (symZipWith3 (mkFma16 mm) xs ys zs)
  | [], _, _, _, _, _ => fun _ h => by simp [symZipWith3] at h
  | _ :: _, [], _, _, _, _ => fun _ h => by simp [symZipWith3] at h
  | _ :: _, _ :: _, [], _, _, _ => fun _ h => by simp [symZipWith3] at h
  | x :: xr, y :: yr, z :: zr, hx, hy, hz => by
    intro s hs; simp only [symZipWith3, List.mem_cons] at hs
    rcases hs with rfl | hrest
    · exact symSWf_mkFma16 (hx x (by simp)) (hy y (by simp)) (hz z (by simp))
    · exact symVWf_zipWith3_fma16 (fun t ht => hx t (by simp [ht])) (fun t ht => hy t (by simp [ht])) (fun t ht => hz t (by simp [ht])) s hrest

private theorem symValWf_symAirCall {maxVer : Nat} {mm : MathMode} {vlk : Nat → Nat → Nat}
    {fnName : String} {args : List SymVal} {res : SymVal}
    (hArgs : ∀ a ∈ args, symValWf maxVer a)
    (hCall : symAirCall mm vlk fnName args = some (some res)) :
    symValWf maxVer res := by
  have hAV : ∀ i, symVWf maxVer ((args.getD i (.vec [])).asVec) := by
    intro i; rcases getD_mem_or_default args i (.vec []) with h | h
    · rw [h]; intro _ hm; cases hm
    · have hw := hArgs _ h
      cases hG : args.getD i (.vec []) with
      | vec v => rw [hG] at hw; exact hw
      | agg _ | ptr _ => intro _ hm; simp [SymVal.asVec] at hm
  unfold symAirCall at hCall
  by_cases h : (fnName == "air.discard_fragment") = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fabs" = true
  · simp only [h, ↓reduceIte] at hCall; split at hCall <;>
      (simp only [Option.some.injEq] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact hAV 0 t ht)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_rsqrt" = true
  · simp [h] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact symSWf_mkRsqVlk (hAV 0 t ht)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_sqrt" = true
  · simp [h] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact symSWf_mkSqrt (hAV 0 t ht)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_exp2" = true
  · simp [h] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact symSWf_mkExp2Vlk (hAV 0 t ht)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_log2" = true
  · simp [h] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact symSWf_mkLog2Vlk (hAV 0 t ht)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_fract" = true
  · simp [h] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact hAV 0 t ht
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_sin" = true
  · simp [h] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact hAV 0 t ht
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_cos" = true
  · simp [h] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact hAV 0 t ht
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_floor" = true
  · simp [h] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact hAV 0 t ht
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_round" = true
  · simp [h] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact symSWf_mkFround (hAV 0 t ht)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.saturate" = true
  · simp only [h, ↓reduceIte] at hCall; split at hCall <;>
      (simp only [Option.some.injEq] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact hAV 0 t ht)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.dfdx" = true
  · simp [h] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact hAV 0 t ht
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.dfdy" = true
  · simp [h] at hCall; subst hCall; intro s hs; rcases List.mem_map.mp hs with ⟨t, ht, rfl⟩; exact hAV 0 t ht
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_fmin" = true
  · simp only [h, ↓reduceIte] at hCall
    split at hCall
    · simp only [Option.some.injEq] at hCall; subst hCall; exact symVWf_zipWith_bin (hAV 0) (hAV 1)
    · simp only [Option.some.injEq] at hCall; subst hCall; exact symVWf_zipWith_fminVlk (hAV 0) (hAV 1)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_fmax" = true
  · simp only [h, ↓reduceIte] at hCall; simp only [Option.some.injEq] at hCall; subst hCall; exact symVWf_zipWith_bin (hAV 0) (hAV 1)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fma" = true
  · simp only [h, ↓reduceIte] at hCall
    split at hCall
    · simp only [Option.some.injEq] at hCall; subst hCall; exact symVWf_zipWith3_fma16 (hAV 0) (hAV 1) (hAV 2)
    · simp only [Option.some.injEq] at hCall; subst hCall; exact symVWf_zipWith3_fma (hAV 0) (hAV 1) (hAV 2)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName == "air.dot.v2f32" || fnName == "air.dot.v2f16") = true
  · simp [h] at hCall; subst hCall; intro s hs; simp at hs; subst hs
    exact ⟨symSWf_getD (hAV 0) 0, symSWf_getD (hAV 0) 1, symSWf_getD (hAV 1) 0, symSWf_getD (hAV 1) 1⟩
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName == "air.dot.v3f32" || fnName == "air.dot.v3f16") = true
  · simp [h] at hCall; subst hCall; intro s hs; simp at hs; subst hs
    exact ⟨symSWf_getD (hAV 0) 0, symSWf_getD (hAV 0) 1, symSWf_getD (hAV 0) 2,
           symSWf_getD (hAV 1) 0, symSWf_getD (hAV 1) 1, symSWf_getD (hAV 1) 2⟩
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName == "air.dot.v4f32" || fnName == "air.dot.v4f16") = true
  · simp [h] at hCall; subst hCall; intro s hs; simp at hs; subst hs
    exact ⟨symSWf_getD (hAV 0) 0, symSWf_getD (hAV 0) 1, symSWf_getD (hAV 0) 2, symSWf_getD (hAV 0) 3,
           symSWf_getD (hAV 1) 0, symSWf_getD (hAV 1) 1, symSWf_getD (hAV 1) 2, symSWf_getD (hAV 1) 3⟩
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.get_width_" = true
  · simp only [h, ↓reduceIte] at hCall
    split at hCall <;> (simp only [Option.some.injEq] at hCall; subst hCall; intro s hs; simp at hs; subst hs; trivial)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.get_height_" = true
  · simp only [h, ↓reduceIte] at hCall
    split at hCall <;> (simp only [Option.some.injEq] at hCall; subst hCall; intro s hs; simp at hs; subst hs; trivial)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName.startsWith "air.sample_" || fnName.startsWith "air.gather_") = true
  · simp only [h, ↓reduceIte] at hCall
    cases hPtr : (args.getD 0 (.vec [])).asPtr with
    | none =>
      simp only [hPtr, Option.some.injEq] at hCall; subst hCall
      intro f hf; simp at hf; subst hf; intro s hs; simp at hs; subst hs; trivial
    | some p =>
      simp only [hPtr] at hCall
      cases p with
      | texture idx isD isSh isHf tt =>
        by_cases hG : fnName.startsWith "air.gather_" = true
        · simp only [hG, ↓reduceIte] at hCall
          by_cases hC : (args.getD (if isD then 3 else 2) (.vec [])).asVec.length ≤ 4
          · simp only [hC, ↓reduceIte] at hCall
            simp only [Option.some.injEq] at hCall; subst hCall
            intro f hf; simp at hf; subst hf; intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩
            exact symSWf_mkSampleSym (hAV _) (by simp) (by simp) (by simp) (by simp)
          · simp only [hC, ↓reduceIte] at hCall; cases hCall
        · simp only [hG, Bool.false_eq_true, ↓reduceIte] at hCall
          cases isSh
          · simp only [Bool.false_eq_true, ↓reduceIte] at hCall
            by_cases hGr : (fnName.splitOn "_grad").length > 1
            · simp only [hGr, ↓reduceIte] at hCall
              let cIdx := if isD then 3 else 2
              by_cases hC : (decide ((args.getD cIdx (.vec [])).asVec.length ≤ 4) &&
                  decide (0 < (args.getD (cIdx + 1) (.vec [])).asVec.length) &&
                  ((args.getD (cIdx + 1) (.vec [])).asVec.length == (args.getD (cIdx + 2) (.vec [])).asVec.length) &&
                  decide ((args.getD (cIdx + 1) (.vec [])).asVec.length ≤ 3)) = true
              · simp only [cIdx] at hC; simp only [hC, ↓reduceIte, Option.some.injEq] at hCall; subst hCall
                intro f hf; simp at hf; subst hf; by_cases hD : isD = true
                · simp only [hD, ↓reduceIte]
                  intro s hs; simp at hs; subst hs
                  exact symSWf_mkSampleSym (hAV _) (by simp) (by simp) (fun _ h => by cases h; exact hAV _) (fun _ h => by cases h; exact hAV _)
                · simp only [hD, Bool.false_eq_true, ↓reduceIte]
                  intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩
                  exact symSWf_mkSampleSym (hAV _) (by simp) (by simp) (fun _ h => by cases h; exact hAV _) (fun _ h => by cases h; exact hAV _)
              · simp only [cIdx] at hC; simp only [hC, Bool.false_eq_true, ↓reduceIte] at hCall; cases hCall
            · simp only [hGr, ↓reduceIte] at hCall
              let cIdx := if isD then 3 else 2
              let isLodIdx := if tt == TexType.cube then 3 else (if isD then 6 else 5)
              by_cases hC : (decide ((args.getD cIdx (.vec [])).asVec.length ≤ 4) &&
                  isBoolConstSym ((args.getD isLodIdx (.vec [])).asVec.getD 0 sUndef)) = true
              · simp only [cIdx, isLodIdx] at hC; simp only [hC, ↓reduceIte, Option.some.injEq] at hCall; subst hCall
                intro f hf; simp at hf; subst hf; by_cases hD : isD = true
                · simp only [hD, ↓reduceIte]
                  intro s hs; simp at hs; subst hs
                  exact symSWf_mkSampleSym (hAV _) (fun _ h => by cases h; exact symSWf_getD (hAV _) _) (by simp) (by simp) (by simp)
                · simp only [hD, Bool.false_eq_true, ↓reduceIte]
                  intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩
                  exact symSWf_mkSampleSym (hAV _) (fun _ h => by cases h; exact symSWf_getD (hAV _) _) (by simp) (by simp) (by simp)
              · simp only [cIdx, isLodIdx] at hC; simp only [hC, Bool.false_eq_true, ↓reduceIte] at hCall; cases hCall
          by_cases hC : ((args.getD 3 (.vec [])).asVec.length ≤ 4) = true ∧
              isBoolConstSym ((args.getD 7 (.vec [])).asVec.getD 0 sUndef) = true
          · simp only [hC.1, hC.2, decide_true, Bool.and_self, ↓reduceIte, Option.some.injEq] at hCall; subst hCall
            intro f hf; simp at hf; subst hf; intro s hs; simp at hs; subst hs
            exact symSWf_mkSampleSym (hAV _) (fun _ h => by cases h; exact symSWf_getD (hAV _) _)
              (fun _ h => by cases h; exact symSWf_getD (hAV _) _) (by simp) (by simp)
          · have hF : (decide ((args.getD 3 (.vec [])).asVec.length ≤ 4) &&
                isBoolConstSym ((args.getD 7 (.vec [])).asVec.getD 0 sUndef)) = false := by
              cases h1 : decide ((args.getD 3 (.vec [])).asVec.length ≤ 4) <;>
              cases h2 : isBoolConstSym ((args.getD 7 (.vec [])).asVec.getD 0 sUndef) <;> simp_all
            simp only [hF, Bool.false_eq_true, ↓reduceIte] at hCall; cases hCall
      | _ =>
        simp only [Option.some.injEq] at hCall; subst hCall
        intro f hf; simp at hf; subst hf; intro s hs; simp at hs; subst hs; trivial
  · simp [h] at hCall

-- ============================================================================
-- Non-Int / Merge / Unary / Binary / Ternary Sym-to-Concrete Lemmas
-- ============================================================================

theorem evalSymS_symClampI32_nonI32 (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (val : SymS) (lo hi : UInt32)
    (h : ∀ w, evalSymS O mm env irE hist val ≠ .vI32 w) :
    ∀ w, evalSymS O mm env irE hist (symClampI32 mm val (sI32 lo) (sI32 hi)) ≠ .vI32 w := by
  unfold symClampI32
  simp only [evalSymS_symSelectVal, evalSymS_symIcmp, evalSymS, evalSymLeaf, evalSymBinary]
  cases hv : evalSymS O mm env irE hist val with
  | vI32 u => exact absurd hv (h u)
  | vBool _ | vF32 _ | vF16 _ | vUndef => intro w hc; cases hc

theorem evalSymV_symApplyDefOverlays_nonI32 (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (defs : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits))
    (effIdx : SymS)
    (hEff : ∀ w, evalSymS O mm env irE hist effIdx ≠ .vI32 w) :
    ∀ (base : SymV), base.length = 4 →
      (∀ c, c < 4 → evalSymS O mm env irE hist (base.getD c sUndef) = .vUndef) →
      evalSymV O mm env irE hist (symApplyDefOverlays mm defs effIdx base) =
        evalSymV O mm env irE hist base := by
  induction defs with
  | nil => intro _ _ _; rfl
  | cons d rest ih =>
    rcases d with ⟨k, x, y, z, w⟩
    intro base hLen hBase
    simp only [symApplyDefOverlays, List.foldl_cons]
    have hCmp : evalSymS O mm env irE hist (symIcmp .eq effIdx (sI32 (UInt32.ofNat k))) = .vUndef := by
      simp only [evalSymS_symIcmp, evalSymS, evalSymLeaf, evalSymBinary]
      cases hv : evalSymS O mm env irE hist effIdx with
      | vI32 u => exact absurd hv (hEff u)
      | vBool _ | vF32 _ | vF16 _ | vUndef => rfl
    let nextBase : SymV := (List.range 4).map fun c =>
      symSelectVal mm (symIcmp .eq effIdx (sI32 (UInt32.ofNat k)))
        ([sF32 x, sF32 y, sF32 z, sF32 w].getD c sUndef) (base.getD c sUndef)
    have hNextLen : nextBase.length = 4 := by simp [nextBase]
    have hNext : ∀ c, c < 4 → evalSymS O mm env irE hist (nextBase.getD c sUndef) = .vUndef := by
      intro c hc
      simp only [nextBase, List.getD, List.getElem?_map, List.getElem?_range hc, Option.map_some,
                 Option.getD_some, evalSymS_symSelectVal, hCmp, evalSymTernary]
    change evalSymV O mm env irE hist (symApplyDefOverlays mm rest effIdx nextBase) =
      evalSymV O mm env irE hist base
    rw [ih nextBase hNextLen hNext]
    have hBaseEq : evalSymV O mm env irE hist base = [.vUndef, .vUndef, .vUndef, .vUndef] := by
      have hEta := vec4_eta (evalSymV_length O mm env irE hist base ▸ hLen)
      rw [← hEta]
      simp only [evalSymS_getD_map, hBase 0 (by omega), hBase 1 (by omega), hBase 2 (by omega), hBase 3 (by omega)]
    rw [hBaseEq]
    simp only [nextBase, evalSymV, show List.range 4 = [0, 1, 2, 3] by decide,
               List.map_cons, List.map_nil, evalSymS_symSelectVal, hCmp, evalSymTernary]

theorem evalSymS_symWriteMaskMerge (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (base val : SymV) (mask : Nat) :
    evalSymV O mm env irE hist (symWriteMaskMerge base val mask) =
      writeMaskMergeVec (evalSymV O mm env irE hist base) (evalSymV O mm env irE hist val) mask := by
  unfold symWriteMaskMerge writeMaskMergeVec
  simp only [evalSymV, List.map_map, Function.comp_def]
  apply List.map_congr_left
  intro c _
  by_cases hb : ((mask &&& (1 <<< c)) != 0) = true
  · simp only [hb, ↓reduceIte]
    have h := evalSymS_getD_map O mm env irE hist val c; simpa [evalSymV] using h.symm
  · simp only [hb, Bool.false_eq_true, ↓reduceIte]
    have h := evalSymS_getD_map O mm env irE hist base c; simpa [evalSymV] using h.symm

theorem evalSymS_symIrUnaryLane (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : UnaryKind) (srcTy : ScalarType) (s : SymS)
    (hNotF16 : (op = .neg ∨ op = .abs ∨ op = .saturate) → ∀ x, evalSymS O mm env irE hist s ≠ .vF16 x) :
    evalSymS O mm env irE hist (symIrUnaryLane mm op srcTy s) =
      evalIrUnaryLane O mm op srcTy (evalSymS O mm env irE hist s) := by
  cases op with
  | intToFloat =>
    unfold symIrUnaryLane evalIrUnaryLane
    cases srcTy <;> cases hs : evalSymS O mm env irE hist s <;> simp [evalSymS, evalSymUnary, hs]
  | rcp =>
    unfold symIrUnaryLane evalIrUnaryLane
    simp only [evalSymS, evalSymUnary]
    cases hs : evalSymS O mm env irE hist s with
    | vF32 x =>
      by_cases hfm : (mm == .fastMath && O.isGe1e6 x) = true
      · simp only [hfm, ↓reduceIte]
        have hge : O.isGe1e6 x = true := (Bool.and_eq_true _ _ |>.mp hfm).2
        exact congrArg SVal.vF32 (hL.fast_rcp_ge1e6 x hge).symm
      · simp only [hfm, Bool.false_eq_true, ↓reduceIte]
    | vBool _ | vI32 _ | vF16 _ | vUndef => rfl
  | rsq =>
    unfold symIrUnaryLane evalIrUnaryLane
    simp only [evalSymS, evalSymUnary]
    cases hs : evalSymS O mm env irE hist s with
    | vF32 x =>
      by_cases hfm : (mm == .fastMath && O.isGe1e6 x) = true
      · simp only [hfm, ↓reduceIte]
        have hge : O.isGe1e6 x = true := (Bool.and_eq_true _ _ |>.mp hfm).2
        exact congrArg SVal.vF32 (hL.fast_rsq_ge1e6 x hge).symm
      · simp only [hfm, Bool.false_eq_true, ↓reduceIte]
    | vBool _ | vI32 _ | vF16 _ | vUndef => rfl
  | log2 =>
    unfold symIrUnaryLane evalIrUnaryLane
    simp only [evalSymS, evalSymUnary]
    cases hs : evalSymS O mm env irE hist s with
    | vF32 x =>
      by_cases hfm : (mm == .fastMath && O.isGe1e6 x) = true
      · simp only [hfm, ↓reduceIte]
        have hge : O.isGe1e6 x = true := (Bool.and_eq_true _ _ |>.mp hfm).2
        exact congrArg SVal.vF32 (hL.fast_log2_ge1e6 x hge).symm
      · simp only [hfm, Bool.false_eq_true, ↓reduceIte]
    | vBool _ | vI32 _ | vF16 _ | vUndef => rfl
  | sqrt =>
    unfold symIrUnaryLane evalIrUnaryLane
    rw [evalSymS_mkSqrt O hL]
    simp only [evalSymS, evalSymUnary]
    cases evalSymS O mm env irE hist s <;> rfl
  | round =>
    unfold symIrUnaryLane evalIrUnaryLane
    rw [evalSymS_mkFround O hL]
    simp only [evalSymS, evalSymUnary]
    cases evalSymS O mm env irE hist s <;> rfl
  | floatToInt =>
    unfold symIrUnaryLane evalIrUnaryLane
    rw [evalSymS_mkFpToSi O hL]
    simp only [evalSymS, evalSymUnary, evalSymS_mkFround O hL]
    cases evalSymS O mm env irE hist s <;> rfl
  | exp2 =>
    unfold symIrUnaryLane evalIrUnaryLane
    rw [evalSymS_mkExp2 O hL]
    simp only [evalSymS, evalSymUnary]
    cases evalSymS O mm env irE hist s <;> rfl
  | neg =>
    unfold symIrUnaryLane evalIrUnaryLane
    simp only [Bool.false_eq_true, ↓reduceIte, evalSymS, evalSymUnary]
    cases hs : evalSymS O mm env irE hist s with
    | vF16 x => exact absurd hs (hNotF16 (Or.inl rfl) x)
    | vBool _ | vI32 _ | vF32 _ | vUndef => rfl
  | abs =>
    unfold symIrUnaryLane evalIrUnaryLane
    simp only [Bool.false_eq_true, ↓reduceIte, evalSymS, evalSymUnary]
    cases hs : evalSymS O mm env irE hist s with
    | vF16 x => exact absurd hs (hNotF16 (Or.inr (Or.inl rfl)) x)
    | vBool _ | vI32 _ | vF32 _ | vUndef => rfl
  | saturate =>
    unfold symIrUnaryLane evalIrUnaryLane
    simp only [Bool.false_eq_true, ↓reduceIte, evalSymS, evalSymUnary]
    cases hs : evalSymS O mm env irE hist s with
    | vF16 x => exact absurd hs (hNotF16 (Or.inr (Or.inr rfl)) x)
    | vBool _ | vI32 _ | vF32 _ | vUndef => rfl
  | _ =>
    unfold symIrUnaryLane evalIrUnaryLane
    simp only [evalSymS, evalSymUnary]
    cases evalSymS O mm env irE hist s <;> rfl

theorem evalSymS_symIrUnaryLane_f16 (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : UnaryKind) (hOp : op = .neg ∨ op = .abs ∨ op = .saturate)
    (srcTy : ScalarType) (s : SymS)
    (hF16 : svalHasScalar .float16 (evalSymS O mm env irE hist s)) :
    evalSymS O mm env irE hist (symIrUnaryLane mm op srcTy s true) =
      evalIrUnaryLane O mm op srcTy (evalSymS O mm env irE hist s) := by
  rcases hOp with rfl | rfl | rfl <;>
    simp only [symIrUnaryLane, evalIrUnaryLane, ↓reduceIte, evalSymS, evalSymUnary] <;>
    cases hs : evalSymS O mm env irE hist s <;> rw [hs] at hF16 <;> simp only [svalHasScalar] at hF16 <;> try contradiction <;> rfl

private theorem evalSymS_symIrBinaryLane_f32 (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : BinaryKind) (lhsTy : ScalarType) (hF : lhsTy.isFloat = true) (hNb : lhsTy ≠ .bool)
    (a b : SymS)
    (hA : svalHasScalar .float32 (evalSymS O mm env irE hist a))
    (hB : svalHasScalar .float32 (evalSymS O mm env irE hist b)) :
    evalSymS O mm env irE hist (symIrBinaryLane mm op lhsTy a b) =
      evalIrBinaryLane O mm op lhsTy (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b) := by
  have _ := hB
  have hBne : (lhsTy == .bool) = false := beq_false_of_ne hNb
  cases op <;>
    simp only [symIrBinaryLane, evalIrBinaryLane, hF, hBne, ↓reduceIte, Bool.false_eq_true]
  all_goals (try rw [evalSymS_mkFsub O hL])
  all_goals (try rw [evalSymS_mkFmul O hL])
  all_goals (try simp only [evalSymS, evalSymBinary])
  all_goals (try simp only [evalSymLeaf])
  all_goals (
    cases ha : evalSymS O mm env irE hist a <;> cases hb : evalSymS O mm env irE hist b <;>
    rw [ha] at hA <;> rw [hb] at hB <;> simp only [svalHasScalar] at hA hB <;> try contradiction <;> rfl)

private theorem evalSymS_symIrBinaryLane_int (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : BinaryKind) (lhsTy : ScalarType) (hInt : lhsTy = .int32 ∨ lhsTy = .uint32)
    (a b : SymS)
    (hA : svalHasScalar lhsTy (evalSymS O mm env irE hist a))
    (hB : svalHasScalar lhsTy (evalSymS O mm env irE hist b)) :
    evalSymS O mm env irE hist (symIrBinaryLane mm op lhsTy a b) =
      evalIrBinaryLane O mm op lhsTy (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b) := by
  rcases hInt with rfl | rfl <;>
  cases op <;> simp only [symIrBinaryLane, evalIrBinaryLane, ScalarType.isFloat,
    show (ScalarType.int32 == .bool) = false by decide, show (ScalarType.uint32 == .bool) = false by decide,
    ↓reduceIte, Bool.false_eq_true, evalSymS, evalSymLeaf, evalSymBinary, evalIntBinOp] <;>
    cases ha : evalSymS O mm env irE hist a <;> cases hb : evalSymS O mm env irE hist b <;>
    rw [ha] at hA <;> rw [hb] at hB <;> simp only [svalHasScalar] at hA hB <;> try contradiction <;> rfl

private theorem evalSymS_symIrBinaryLane_bool (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : BinaryKind) (a b : SymS)
    (hA : svalHasScalar .bool (evalSymS O mm env irE hist a))
    (hB : svalHasScalar .bool (evalSymS O mm env irE hist b)) :
    evalSymS O mm env irE hist (symIrBinaryLane mm op .bool a b) =
      evalIrBinaryLane O mm op .bool (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b) := by
  have _ := hB
  cases op <;> simp only [symIrBinaryLane, evalIrBinaryLane, ScalarType.isFloat, beq_self_eq_true,
    ↓reduceIte, Bool.false_eq_true, evalSymS, evalSymLeaf, evalSymBinary] <;>
    cases ha : evalSymS O mm env irE hist a <;> cases hb : evalSymS O mm env irE hist b <;>
    rw [ha] at hA <;> rw [hb] at hB <;> simp only [svalHasScalar] at hA hB <;> try contradiction <;> rfl

theorem evalSymS_symIrBinaryLane (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : BinaryKind) (lhsTy : ScalarType) (a b : SymS)
    (hA : svalHasScalar (postF32 lhsTy) (evalSymS O mm env irE hist a))
    (hB : svalHasScalar (postF32 lhsTy) (evalSymS O mm env irE hist b)) :
    evalSymS O mm env irE hist (symIrBinaryLane mm op lhsTy a b) =
      evalIrBinaryLane O mm op lhsTy
        (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b) := by
  cases lhsTy with
  | float32 => exact evalSymS_symIrBinaryLane_f32 O hL mm env irE hist op .float32 rfl (by decide) a b hA hB
  | float16 => exact evalSymS_symIrBinaryLane_f32 O hL mm env irE hist op .float16 rfl (by decide) a b hA hB
  | int32 => exact evalSymS_symIrBinaryLane_int O mm env irE hist op .int32 (Or.inl rfl) a b hA hB
  | uint32 => exact evalSymS_symIrBinaryLane_int O mm env irE hist op .uint32 (Or.inr rfl) a b hA hB
  | bool => exact evalSymS_symIrBinaryLane_bool O mm env irE hist op a b hA hB
  | void =>
    have haU : evalSymS O mm env irE hist a = .vUndef := by
      cases ha : evalSymS O mm env irE hist a <;> rw [ha] at hA <;> simp [postF32, svalHasScalar] at hA ⊢
    have hbU : evalSymS O mm env irE hist b = .vUndef := by
      cases hb : evalSymS O mm env irE hist b <;> rw [hb] at hB <;> simp [postF32, svalHasScalar] at hB ⊢
    cases op <;> simp [symIrBinaryLane, evalIrBinaryLane, ScalarType.isFloat, evalSymS, evalSymLeaf, evalSymBinary, haU, hbU]

theorem evalSymS_symIrBinaryLane_f16 (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : BinaryKind)
    (hOp : op = .add ∨ op = .sub ∨ op = .mul ∨ op = .min ∨ op = .max ∨ op = .slt ∨ op = .sge ∨
           op = .eq ∨ op = .ne ∨ op = .gt ∨ op = .ge ∨ op = .lt ∨ op = .le)
    (a b : SymS)
    (hA : svalHasScalar .float16 (evalSymS O mm env irE hist a))
    (hB : svalHasScalar .float16 (evalSymS O mm env irE hist b)) :
    evalSymS O mm env irE hist (symIrBinaryLane mm op .float16 a b true) =
      evalIrBinaryLane O mm op .float16
        (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b) := by
  have _ := hB
  rcases hOp with rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl <;>
    simp only [symIrBinaryLane, evalIrBinaryLane, ↓reduceIte]
  all_goals (try rw [evalSymS_mkFsub16 O hL])
  all_goals (simp only [evalSymS, evalSymBinary])
  all_goals (
    cases ha : evalSymS O mm env irE hist a <;> cases hb : evalSymS O mm env irE hist b <;>
    rw [ha] at hA <;> try (rw [hb] at hB) <;> simp only [svalHasScalar] at hA hB <;> first | contradiction | rfl)

theorem evalSymS_symIrTernaryLane (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : TernaryKind) (a b c : SymS)
    (hNotF16 : ∀ x, evalSymS O mm env irE hist a ≠ .vF16 x) :
    evalSymS O mm env irE hist (symIrTernaryLane mm op a b c) =
      evalIrTernaryLane O mm op
        (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b)
        (evalSymS O mm env irE hist c) := by
  cases op with
  | mad =>
    unfold symIrTernaryLane evalIrTernaryLane
    simp only [Bool.false_eq_true, ↓reduceIte]
    rw [evalSymS_mkFma O hL mm]
    simp only [evalSymS, evalSymTernary]
    cases ha : evalSymS O mm env irE hist a with
    | vF16 x => exact absurd ha (hNotF16 x)
    | vBool _ | vI32 _ | vF32 _ | vUndef =>
      cases evalSymS O mm env irE hist b <;> cases evalSymS O mm env irE hist c <;> rfl
  | lrp =>
    simp only [symIrTernaryLane, evalIrTernaryLane, Bool.false_eq_true, ↓reduceIte, evalSymS, evalSymTernary]
    cases ha : evalSymS O mm env irE hist a with
    | vF16 x => exact absurd ha (hNotF16 x)
    | vBool _ | vI32 _ | vF32 _ | vUndef =>
      cases evalSymS O mm env irE hist b <;> cases evalSymS O mm env irE hist c <;> rfl
  | cmp =>
    unfold symIrTernaryLane evalIrTernaryLane
    simp only [Bool.false_eq_true, ↓reduceIte]
    by_cases hbc : (b = sF32 bitsOneF32 ∧ c = sF32 bitsZeroF32)
    · rcases hbc with ⟨rfl, rfl⟩
      simp only [decide_true, Bool.and_self, ↓reduceIte, evalSymS, evalSymLeaf, evalSymBinary,
                 ExtOracle.sgeD3d9]
      cases ha : evalSymS O mm env irE hist a with
      | vF32 x => cases hc : O.fcmp .oge x bitsZeroF32 <;> simp [hc]
      | vF16 x => exact absurd ha (hNotF16 x)
      | vBool _ | vI32 _ | vUndef => rfl
    · have hf : (decide (b = sF32 bitsOneF32) && decide (c = sF32 bitsZeroF32)) = false := by
        cases hb : decide (b = sF32 bitsOneF32) <;> cases hc : decide (c = sF32 bitsZeroF32) <;> simp
        exact absurd ⟨of_decide_eq_true hb, of_decide_eq_true hc⟩ hbc
      simp only [hf, Bool.false_eq_true, ↓reduceIte, evalSymS, evalSymTernary]
      cases ha : evalSymS O mm env irE hist a with
      | vF16 x => exact absurd ha (hNotF16 x)
      | vBool _ | vI32 _ | vF32 _ | vUndef => rfl
  | cnd =>
    simp only [symIrTernaryLane, evalIrTernaryLane, Bool.false_eq_true, ↓reduceIte, evalSymS, evalSymTernary]
    cases ha : evalSymS O mm env irE hist a with
    | vF16 x => exact absurd ha (hNotF16 x)
    | vBool _ | vI32 _ | vF32 _ | vUndef => rfl
  | select =>
    simp only [symIrTernaryLane, evalIrTernaryLane, evalSymS, evalSymTernary]
    cases evalSymS O mm env irE hist a <;> try rfl
    rename_i bv; cases bv <;> rfl
  | dp2Add =>
    simp only [symIrTernaryLane, evalIrTernaryLane, evalSymS, evalSymLeaf]

theorem evalSymS_symIrTernaryLane_f16 (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : TernaryKind) (a b c : SymS)
    (hA : svalHasScalar .float16 (evalSymS O mm env irE hist a))
    (hOp : op = .mad ∨ op = .lrp ∨ op = .cmp ∨ op = .cnd) :
    evalSymS O mm env irE hist (symIrTernaryLane mm op a b c true) =
      evalIrTernaryLane O mm op
        (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b)
        (evalSymS O mm env irE hist c) := by
  rcases hOp with rfl | rfl | rfl | rfl
  · unfold symIrTernaryLane evalIrTernaryLane
    simp only [↓reduceIte]
    rw [evalSymS_mkFma16 O hL mm]
    simp only [evalSymS, evalSymTernary]
    cases ha : evalSymS O mm env irE hist a <;> rw [ha] at hA <;> simp only [svalHasScalar] at hA <;> try contradiction
    all_goals (cases evalSymS O mm env irE hist b <;> cases evalSymS O mm env irE hist c <;> rfl)
  · simp only [symIrTernaryLane, evalIrTernaryLane, ↓reduceIte, evalSymS, evalSymTernary]
    cases ha : evalSymS O mm env irE hist a <;> rw [ha] at hA <;> simp only [svalHasScalar] at hA <;> try contradiction
    all_goals (cases evalSymS O mm env irE hist b <;> cases evalSymS O mm env irE hist c <;> rfl)
  · unfold symIrTernaryLane evalIrTernaryLane
    simp only [↓reduceIte]
    by_cases hbc : (b = sF16 bitsOneF16 ∧ c = sF16 bitsZeroF16)
    · rcases hbc with ⟨rfl, rfl⟩
      simp only [decide_true, Bool.and_self, ↓reduceIte, evalSymS, evalSymLeaf, evalSymBinary,
                 ExtOracle.sge16D3d9]
      cases ha : evalSymS O mm env irE hist a with
      | vF16 x => cases hc : O.fcmp16 .oge x bitsZeroF16 <;> simp [hc]
      | vUndef => rfl
      | vBool _ | vI32 _ | vF32 _ => rw [ha] at hA; try exact hA.elim
    · have hf : (decide (b = sF16 bitsOneF16) && decide (c = sF16 bitsZeroF16)) = false := by
        cases hb : decide (b = sF16 bitsOneF16) <;> cases hc : decide (c = sF16 bitsZeroF16) <;> simp
        exact absurd ⟨of_decide_eq_true hb, of_decide_eq_true hc⟩ hbc
      simp only [hf, Bool.false_eq_true, ↓reduceIte, evalSymS, evalSymTernary]
      cases ha : evalSymS O mm env irE hist a <;> rw [ha] at hA <;> simp only [svalHasScalar] at hA <;> first | contradiction | rfl
  · simp only [symIrTernaryLane, evalIrTernaryLane, ↓reduceIte, evalSymS, evalSymTernary]
    cases ha : evalSymS O mm env irE hist a <;> rw [ha] at hA <;> simp only [svalHasScalar] at hA <;> first | contradiction | rfl

-- ============================================================================
-- Symbolic `sampleTex` Soundness & Well-Formedness
-- ============================================================================

private theorem evalSymV_symExecIrSample (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (cfg : IrModuleCfg) (outScalar : ScalarType) (sid : Nat) (kind : SampleKind)
    (cv : SymV) (bv dxv dyv : Option SymV) (proj flip2D : Bool)
    (hSmpLen : ∀ key, (O.sampleTex key).length = 4)
    (hTileLen : ∀ slot, (env.tileColor slot).length = 4)
    (hGrad : ∀ sd, cfg.samplers[sid]? = some sd → sd.fusedTileSlot = none →
      sd.isShadow = false → kind = .grad →
      let need := if sd.texType == .cube || sd.texType == .volume then 3 else 2
      0 < ((dxv.getD []).take need).length ∧
      ((dxv.getD []).take need).length = ((dyv.getD []).take need).length) :
    evalSymV O mm env irE hist (symExecIrSample mm cfg outScalar sid kind cv bv dxv dyv proj flip2D) =
      evalIrSampleVal O mm cfg env outScalar sid kind
        (evalSymV O mm env irE hist cv) (bv.map (evalSymV O mm env irE hist))
        (dxv.map (evalSymV O mm env irE hist)) (dyv.map (evalSymV O mm env irE hist)) proj flip2D := by
  unfold evalIrSampleVal
  have h4Vec : ∀ (key : SampleKey),
      (List.range 4).map (fun lane => (O.sampleTex key).getD lane .vUndef) = O.sampleTex key := by
    intro key
    apply List.ext_getElem
    · simp [hSmpLen key]
    · intro i h1 h2
      simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
  have hFbin : ∀ op fm (a b : SymS),
      evalSymS O mm env irE hist (.bin (.fbin op fm) a b) =
        evalFbinS O op fm (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b) := by
    intro op fm a b; simp only [evalSymS, evalSymBinary, evalFbinS]
    cases evalSymS O mm env irE hist a <;> cases evalSymS O mm env irE hist b <;> rfl
  unfold symExecIrSample
  cases hs : cfg.samplers[sid]? with
  | none => rfl
  | some sd =>
    dsimp only
    cases hf : sd.fusedTileSlot with
    | some slot =>
      have hTv : evalSymV O mm env irE hist ((List.range 4).map fun c => .leaf (.tileColor slot c)) =
          env.tileColor slot := by
        simp only [evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf]
        apply List.ext_getElem
        · simp [hTileLen slot]
        · intro i h1 h2
          simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
      cases hOut : (outScalar == .float16)
      · simpa using hTv
      · simp only [↓reduceIte]
        rw [show evalSymV O mm env irE hist (List.map (SymS.un .fpTrunc) (List.map (fun c => SymS.leaf (.tileColor slot c)) (List.range 4))) =
            ((List.range 4).map fun c => evalSymS O mm env irE hist (.leaf (.tileColor slot c))).map (toF16 O) by
          simp only [evalSymV, List.map_map, Function.comp_def]
          apply List.map_congr_left; intro c _
          simp only [evalSymS, evalSymLeaf]; cases (env.tileColor slot).getD c .vUndef <;> rfl]
        exact congrArg (List.map (toF16 O)) hTv
    | none =>
      let needLanes := if sd.texType == .cube || sd.texType == .volume then 3 else 2
      let doProj := (kind == .project || proj) && (sd.isShadow || sd.texType != .cube)
      let baseCoordS :=
        if doProj then
          let w := cv.getD 3 sUndef
          let raw := if sd.isShadow then [cv.getD 0 sUndef, cv.getD 1 sUndef, cv.getD 2 sUndef]
                     else cv.take needLanes
          raw.map fun x => .bin (.fbin .div (mm == .fastMath)) x w
        else
          if sd.isShadow then cv.take 2 else cv.take needLanes
      let baseCoordV :=
        if doProj then
          let w := (evalSymV O mm env irE hist cv).getD 3 .vUndef
          let raw := if sd.isShadow then [(evalSymV O mm env irE hist cv).getD 0 .vUndef,
                                          (evalSymV O mm env irE hist cv).getD 1 .vUndef,
                                          (evalSymV O mm env irE hist cv).getD 2 .vUndef]
                     else (evalSymV O mm env irE hist cv).take needLanes
          raw.map fun s => evalFbinS O .div (mm == .fastMath) s w
        else
          if sd.isShadow then (evalSymV O mm env irE hist cv).take 2
          else (evalSymV O mm env irE hist cv).take needLanes
      have hBC : evalSymV O mm env irE hist baseCoordS = baseCoordV := by
        dsimp only [baseCoordS, baseCoordV]
        by_cases hP : doProj = true
        · simp only [hP, ↓reduceIte]
          by_cases hS : sd.isShadow = true
          · simp only [hS, ↓reduceIte, evalSymV, List.map_cons, List.map_nil, hFbin]
            rw [← evalSymS_getD_map, ← evalSymS_getD_map, ← evalSymS_getD_map, ← evalSymS_getD_map]; rfl
          · simp only [hS, Bool.false_eq_true, ↓reduceIte, evalSymV, List.map_map, Function.comp_def,
                       List.map_take, hFbin]
            apply congrArg (List.take needLanes)
            apply List.map_congr_left; intro _ _; rw [← evalSymS_getD_map]; rfl
        · simp only [hP, Bool.false_eq_true, ↓reduceIte]
          by_cases hS : sd.isShadow = true
          · simp only [hS, ↓reduceIte]; exact evalSymV_take O mm env irE hist cv 2
          · simp only [hS, Bool.false_eq_true, ↓reduceIte]; exact evalSymV_take O mm env irE hist cv needLanes
      have hBCLen : baseCoordS.length ≤ 3 := by
        dsimp only [baseCoordS, needLanes]
        by_cases h1 : doProj = true <;> by_cases h2 : sd.isShadow = true <;>
          simp only [h1, h2, Bool.false_eq_true, ↓reduceIte, List.length_map, List.length_take,
                     List.length_cons, List.length_nil]
        · omega
        · by_cases hCV : (sd.texType == .cube || sd.texType == .volume) = true <;> simp [hCV] <;> omega
        · omega
        · by_cases hCV : (sd.texType == .cube || sd.texType == .volume) = true <;> simp [hCV] <;> omega
      have hRef : evalSymS O mm env irE hist
          (if doProj then baseCoordS.getD 2 (sF32 bitsZeroF32)
           else if cv.length ≥ 3 then cv.getD 2 (sF32 bitsZeroF32) else sF32 bitsZeroF32) =
          (if doProj then baseCoordV.getD 2 (.vF32 bitsZeroF32)
           else if (evalSymV O mm env irE hist cv).length ≥ 3 then (evalSymV O mm env irE hist cv).getD 2 (.vF32 bitsZeroF32)
           else .vF32 bitsZeroF32) := by
        have hGDef : ∀ (xs : SymV), evalSymS O mm env irE hist (xs.getD 2 (sF32 bitsZeroF32)) =
            (evalSymV O mm env irE hist xs).getD 2 (.vF32 bitsZeroF32) := by
          intro xs; unfold evalSymV; simp only [List.getD, List.getElem?_map]
          cases xs[2]? <;> rfl
        by_cases hP : doProj = true
        · simp only [hP, ↓reduceIte, hGDef baseCoordS, hBC]
        · simp only [hP, Bool.false_eq_true, ↓reduceIte, evalSymV_length]
          split
          · exact hGDef cv
          · rfl
      let coord2S := if sd.isShadow then baseCoordS.take 2 else baseCoordS
      let coord2V := if sd.isShadow then baseCoordV.take 2 else baseCoordV
      have hC2 : evalSymV O mm env irE hist coord2S = coord2V := by
        dsimp only [coord2S, coord2V]
        by_cases hS : sd.isShadow = true
        · simp only [hS, ↓reduceIte, evalSymV_take, hBC]
        · simp only [hS, Bool.false_eq_true, ↓reduceIte, hBC]
      let coordFinalS :=
        if flip2D && (sd.texType == .twoD || sd.texType == .array2D) then
          [coord2S.getD 0 sUndef, .bin (.fbin .sub (mm == .fastMath)) (sF32 bitsOneF32) (coord2S.getD 1 sUndef)] ++ coord2S.drop 2
        else coord2S
      let coordFinalV :=
        if flip2D && (sd.texType == .twoD || sd.texType == .array2D) then
          [coord2V.getD 0 .vUndef, evalFbinS O .sub (mm == .fastMath) (.vF32 bitsOneF32) (coord2V.getD 1 .vUndef)] ++ coord2V.drop 2
        else coord2V
      have hCF : evalSymV O mm env irE hist coordFinalS = coordFinalV := by
        dsimp only [coordFinalS, coordFinalV]
        by_cases hFl : (flip2D && (sd.texType == .twoD || sd.texType == .array2D)) = true
        · simp only [hFl, ↓reduceIte, evalSymV, List.map_append, List.map_cons, List.map_nil]
          rw [hFbin, show evalSymS O mm env irE hist (coord2S.getD 0 sUndef) = coord2V.getD 0 .vUndef by rw [← evalSymS_getD_map, hC2],
              show evalSymS O mm env irE hist (coord2S.getD 1 sUndef) = coord2V.getD 1 .vUndef by rw [← evalSymS_getD_map, hC2],
              show (coord2S.drop 2).map (evalSymS O mm env irE hist) = coord2V.drop 2 by
                have hDrop := congrArg (List.drop 2) hC2
                simpa only [evalSymV, List.map_drop] using hDrop]
          rfl
        · simp only [hFl, Bool.false_eq_true, ↓reduceIte, hC2]
      have hCFLen : coordFinalS.length ≤ 4 := by
        dsimp only [coordFinalS, coord2S]
        have h2L : (if sd.isShadow then baseCoordS.take 2 else baseCoordS).length ≤ 3 := by
          by_cases hS : sd.isShadow = true
          · simp only [hS, ↓reduceIte, List.length_take]; omega
          · simp only [hS, Bool.false_eq_true, ↓reduceIte]; exact hBCLen
        by_cases hFl : (flip2D && (sd.texType == .twoD || sd.texType == .array2D)) = true
        · simp only [hFl, ↓reduceIte, List.length_append, List.length_cons, List.length_nil, List.length_drop]
          omega
        · simp only [hFl, Bool.false_eq_true, ↓reduceIte]; omega
      have hBias : ∀ (xs : Option SymV),
          evalSymS O mm env irE hist ((xs.map (fun v => v.getD 0 sUndef)).getD (sF32 bitsZeroF32)) =
          ((xs.map (evalSymV O mm env irE hist)).map (fun v => v.getD 0 .vUndef)).getD (.vF32 bitsZeroF32) := by
        intro xs; cases xs with
        | none => rfl
        | some v => simp only [Option.map_some, Option.getD_some, evalSymS_getD_map]
      by_cases hF4 : (kind == .fetch4 && sd.texType == .twoD) = true
      · simp only [hF4, ↓reduceIte]
        have hGCoordLen :
            ([SymS.bin (.fbin .add (mm == .fastMath)) (coordFinalS.getD 0 sUndef)
                (.bin (.fbin .div (mm == .fastMath)) (sF32 bitsFetch4OfsF32) (.un .uiToFp (.leaf (.texWidth sd.index sd.isDepth)))),
              SymS.bin (.fbin .add (mm == .fastMath)) (coordFinalS.getD 1 sUndef)
                (.bin (.fbin .div (mm == .fastMath)) (sF32 bitsFetch4OfsF32) (.un .uiToFp (.leaf (.texHeight sd.index sd.isDepth))))]).length ≤ 4 := by
          simp
        have hGCEval :
            evalSymV O mm env irE hist
              [SymS.bin (.fbin .add (mm == .fastMath)) (coordFinalS.getD 0 sUndef)
                (.bin (.fbin .div (mm == .fastMath)) (sF32 bitsFetch4OfsF32) (.un .uiToFp (.leaf (.texWidth sd.index sd.isDepth)))),
               SymS.bin (.fbin .add (mm == .fastMath)) (coordFinalS.getD 1 sUndef)
                (.bin (.fbin .div (mm == .fastMath)) (sF32 bitsFetch4OfsF32) (.un .uiToFp (.leaf (.texHeight sd.index sd.isDepth))))] =
            [evalFbinS O .add (mm == .fastMath) (coordFinalV.getD 0 .vUndef)
              (.vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texWidth sd.index sd.isDepth)))),
             evalFbinS O .add (mm == .fastMath) (coordFinalV.getD 1 .vUndef)
              (.vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texHeight sd.index sd.isDepth))))] := by
          simp only [evalSymV, List.map_cons, List.map_nil, hFbin]
          rw [show evalSymS O mm env irE hist (coordFinalS.getD 0 sUndef) = coordFinalV.getD 0 .vUndef by rw [← evalSymS_getD_map, hCF],
              show evalSymS O mm env irE hist (coordFinalS.getD 1 sUndef) = coordFinalV.getD 1 .vUndef by rw [← evalSymS_getD_map, hCF]]
          rfl
        have hLane : ∀ lane, evalSymS O mm env irE hist
            (mkSampleSym sd.index .fetch4 sd.texType sd.isDepth false false
              [SymS.bin (.fbin .add (mm == .fastMath)) (coordFinalS.getD 0 sUndef)
                (.bin (.fbin .div (mm == .fastMath)) (sF32 bitsFetch4OfsF32) (.un .uiToFp (.leaf (.texWidth sd.index sd.isDepth)))),
               SymS.bin (.fbin .add (mm == .fastMath)) (coordFinalS.getD 1 sUndef)
                (.bin (.fbin .div (mm == .fastMath)) (sF32 bitsFetch4OfsF32) (.un .uiToFp (.leaf (.texHeight sd.index sd.isDepth))))]
              none none none lane) =
            (O.sampleTex { samplerIdx := sd.index, kind := .fetch4, texType := sd.texType,
                           isDepth := sd.isDepth, isShadow := false, isHalf := false,
                           coord := [evalFbinS O .add (mm == .fastMath) (coordFinalV.getD 0 .vUndef)
                             (.vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texWidth sd.index sd.isDepth)))),
                             evalFbinS O .add (mm == .fastMath) (coordFinalV.getD 1 .vUndef)
                             (.vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texHeight sd.index sd.isDepth))))],
                           biasOrLod := none, ddx := none, ddy := none, shadowRef := none }).getD lane .vUndef := by
          intro lane
          have hm := evalSymS_symSampleMeta O mm env irE hist sd.index .fetch4 sd.texType sd.isDepth false false
            _ none none none lane none hGCoordLen rfl (by simp)
          simpa only [hGCEval, Option.map_none] using hm
        dsimp only [coordFinalS, coordFinalV, coord2S, coord2V, baseCoordS, baseCoordV, doProj, needLanes] at hLane
        simp only [evalSymV, List.map_cons, List.map_nil, hLane]
      · simp only [hF4, Bool.false_eq_true, ↓reduceIte]
        by_cases hSh : sd.isShadow = true
        · simp only [hSh, ↓reduceIte]
          have h0 := evalSymS_symSampleMeta O mm env irE hist sd.index
            (if kind == .lod then .lod else .plain) sd.texType true true false
            coordFinalS
            (some (if kind == .lod || kind == .bias then (bv.map (fun v => v.getD 0 sUndef)).getD (sF32 bitsZeroF32) else sF32 bitsZeroF32))
            none none 0
            (some (.un .fsat (if doProj then baseCoordS.getD 2 (sF32 bitsZeroF32)
                              else if cv.length ≥ 3 then cv.getD 2 (sF32 bitsZeroF32) else sF32 bitsZeroF32)))
            hCFLen rfl (by simp)
          have hRefSat : evalSymS O mm env irE hist (.un .fsat
              (if doProj then baseCoordS.getD 2 (sF32 bitsZeroF32)
               else if cv.length ≥ 3 then cv.getD 2 (sF32 bitsZeroF32) else sF32 bitsZeroF32)) =
              sampleShadowRefSat O
                (if doProj then baseCoordV.getD 2 (.vF32 bitsZeroF32)
                 else if (evalSymV O mm env irE hist cv).length ≥ 3
                      then (evalSymV O mm env irE hist cv).getD 2 (.vF32 bitsZeroF32)
                      else .vF32 bitsZeroF32) := by
            simp only [evalSymS, hRef]; cases _ : (if doProj then _ else _) <;> rfl
          have hBS : evalSymS O mm env irE hist
              (if kind == .lod || kind == .bias then (bv.map (fun v => v.getD 0 sUndef)).getD (sF32 bitsZeroF32) else sF32 bitsZeroF32) =
              (if kind == .lod || kind == .bias then ((bv.map (evalSymV O mm env irE hist)).map (fun v => v.getD 0 .vUndef)).getD (.vF32 bitsZeroF32)
               else .vF32 bitsZeroF32) := by
            cases (kind == .lod || kind == .bias) <;> first | rfl | exact hBias bv
          simp only [Option.map_some, Option.map_none] at h0
          rw [hCF, hRefSat, hBS] at h0
          dsimp only [coordFinalS, coordFinalV, coord2S, coord2V, baseCoordS, baseCoordV, doProj, needLanes, evalSymV] at h0
          simp only [hSh, Bool.true_or, Bool.and_true, ↓reduceIte] at h0 ⊢
          simp only [evalSymV, List.map_replicate, h0]
        · have hShF : sd.isShadow = false := Bool.eq_false_iff.mpr hSh
          simp only [hShF, Bool.false_eq_true, ↓reduceIte]
          by_cases hGr : (kind == .grad) = true
          · simp only [hGr, ↓reduceIte]
            have hGrEq : kind = .grad := eq_of_beq hGr
            have ⟨hPos, hEq⟩ := hGrad sd hs hf hShF hGrEq
            have hDxLen : ((dxv.getD []).take needLanes).length ≤ 3 := by
              dsimp only [needLanes]; simp only [List.length_take]; split <;> omega
            have hDxEq : evalSymV O mm env irE hist ((dxv.getD []).take needLanes) =
                ((dxv.map (evalSymV O mm env irE hist)).getD []).take needLanes := by
              rw [evalSymV_take]; cases dxv <;> rfl
            have hDyEq : evalSymV O mm env irE hist ((dyv.getD []).take needLanes) =
                ((dyv.map (evalSymV O mm env irE hist)).getD []).take needLanes := by
              rw [evalSymV_take]; cases dyv <;> rfl
            have hM : ∀ lane, evalSymS O mm env irE hist
                (mkSampleSym sd.index .grad sd.texType sd.isDepth false sd.isHalf coordFinalS none
                  (some ((dxv.getD []).take needLanes)) (some ((dyv.getD []).take needLanes)) lane) =
                (O.sampleTex { samplerIdx := sd.index, kind := .grad, texType := sd.texType,
                               isDepth := sd.isDepth, isShadow := false, isHalf := sd.isHalf,
                               coord := coordFinalV, biasOrLod := none,
                               ddx := some (((dxv.map (evalSymV O mm env irE hist)).getD []).take needLanes),
                               ddy := some (((dyv.map (evalSymV O mm env irE hist)).getD []).take needLanes),
                               shadowRef := none }).getD lane .vUndef := by
              intro lane
              have hm := evalSymS_symSampleMeta O mm env irE hist sd.index .grad sd.texType sd.isDepth false sd.isHalf
                coordFinalS none (some ((dxv.getD []).take needLanes)) (some ((dyv.getD []).take needLanes)) lane none
                hCFLen rfl (fun dx dy hx hy => by cases hx; cases hy; exact ⟨hPos, hEq, hDxLen⟩)
              simpa [hCF, hDxEq, hDyEq] using hm
            cases hd : sd.isDepth
            · simp only [hd, Bool.false_eq_true, ↓reduceIte] at hM ⊢
              cases hh : sd.isHalf
              · simp only [hh, Bool.false_eq_true, ↓reduceIte, evalSymV, List.map_map, Function.comp_def] at hM ⊢
                refine Eq.trans ?_ (h4Vec _)
                exact List.map_congr_left (fun lane _ => by
                  simpa only [coordFinalS, coordFinalV, coord2S, coord2V, baseCoordS, baseCoordV, doProj, needLanes, hShF, Bool.false_eq_true, Bool.false_or, ↓reduceIte, evalSymV] using hM lane)
              · simp only [hh, ↓reduceIte] at hM ⊢
                let keyH : SampleKey :=
                  { samplerIdx := sd.index, kind := .grad, texType := sd.texType,
                    isDepth := false, isShadow := false, isHalf := true,
                    coord := coordFinalV, biasOrLod := none,
                    ddx := some (((dxv.map (evalSymV O mm env irE hist)).getD []).take needLanes),
                    ddy := some (((dyv.map (evalSymV O mm env irE hist)).getD []).take needLanes),
                    shadowRef := none }
                by_cases hOut : (outScalar == .float16) = true
                · simp only [hOut, ↓reduceIte, evalSymV, List.map_map, Function.comp_def]
                  refine Eq.trans ?_ (h4Vec _)
                  exact List.map_congr_left (fun lane _ => by
                    have hL := hM lane
                    dsimp only [keyH, coordFinalS, coordFinalV, coord2S, coord2V, baseCoordS, baseCoordV, doProj, needLanes, evalSymV] at hL ⊢
                    try simp only [hShF, Bool.false_eq_true, Bool.false_or, ↓reduceIte] at hL ⊢
                    try exact hL)
                · simp only [hOut, Bool.false_eq_true, ↓reduceIte, evalSymV, List.map_map, Function.comp_def]
                  let f16 := sampleHalfToF32 O
                  have hExt : ∀ lane, evalSymS O mm env irE hist
                      (.un .fpExt (mkSampleSym sd.index .grad sd.texType false false true coordFinalS none
                        (some ((dxv.getD []).take needLanes)) (some ((dyv.getD []).take needLanes)) lane)) =
                      f16 ((O.sampleTex keyH).getD lane .vUndef) := by
                    intro lane; simp only [evalSymS, evalSymUnary, hM lane, f16, sampleHalfToF32, keyH]
                    cases (O.sampleTex keyH).getD lane .vUndef <;> rfl
                  have hRhs : (O.sampleTex keyH).map f16 =
                      (List.range 4).map (fun lane => f16 ((O.sampleTex keyH).getD lane .vUndef)) := by
                    rw [← h4Vec keyH, List.map_map]; rfl
                  dsimp only [keyH, coordFinalV, coord2V, baseCoordV, doProj, needLanes, evalSymV] at hRhs hExt
                  simp only [hShF, Bool.false_eq_true, Bool.false_or, ↓reduceIte] at hRhs hExt
                  simp only [Bool.false_or]
                  rw [hRhs]
                  exact List.map_congr_left (fun lane _ => by
                    simpa only [coordFinalS, coordFinalV, coord2S, coord2V, baseCoordS, baseCoordV, doProj, needLanes, hShF, Bool.false_eq_true, Bool.false_or, ↓reduceIte, evalSymV] using hExt lane)
            · simp only [hd, ↓reduceIte, evalSymV, List.map_replicate] at hM ⊢
              simpa only [coordFinalS, coordFinalV, coord2S, coord2V, baseCoordS, baseCoordV, doProj, needLanes, hShF, Bool.false_eq_true, Bool.false_or, ↓reduceIte, evalSymV] using congrArg (List.replicate 4) (hM 0)
          · simp only [hGr, Bool.false_eq_true, ↓reduceIte]
            have hM : ∀ lane, evalSymS O mm env irE hist
                (mkSampleSym sd.index (if kind == .lod then .lod else .plain) sd.texType
                  sd.isDepth false sd.isHalf coordFinalS
                  (some ((bv.map (fun v => v.getD 0 sUndef)).getD (sF32 bitsZeroF32))) none none lane) =
                (O.sampleTex { samplerIdx := sd.index, kind := if kind == .lod then .lod else .plain,
                               texType := sd.texType, isDepth := sd.isDepth, isShadow := false, isHalf := sd.isHalf,
                               coord := coordFinalV,
                               biasOrLod := some (((bv.map (evalSymV O mm env irE hist)).map (fun v => v.getD 0 .vUndef)).getD (.vF32 bitsZeroF32)),
                               ddx := none, ddy := none, shadowRef := none }).getD lane .vUndef := by
              intro lane
              have hm := evalSymS_symSampleMeta O mm env irE hist sd.index
                (if kind == .lod then .lod else .plain) sd.texType sd.isDepth false sd.isHalf
                coordFinalS (some ((bv.map (fun v => v.getD 0 sUndef)).getD (sF32 bitsZeroF32)))
                none none lane none hCFLen rfl (by simp)
              simp only [Option.map_some, Option.map_none] at hm
              rw [hm, hCF, hBias bv]
            cases hd : sd.isDepth
            · simp only [hd, Bool.false_eq_true, ↓reduceIte] at hM ⊢
              cases hh : sd.isHalf
              · simp only [hh, Bool.false_eq_true, ↓reduceIte, evalSymV, List.map_map, Function.comp_def] at hM ⊢
                refine Eq.trans ?_ (h4Vec _)
                exact List.map_congr_left (fun lane _ => by
                  simpa only [coordFinalS, coordFinalV, coord2S, coord2V, baseCoordS, baseCoordV, doProj, needLanes, hShF, Bool.false_eq_true, Bool.false_or, ↓reduceIte, evalSymV] using hM lane)
              · simp only [hh, ↓reduceIte] at hM ⊢
                let keyH : SampleKey :=
                  { samplerIdx := sd.index, kind := if kind == .lod then .lod else .plain,
                    texType := sd.texType, isDepth := false, isShadow := false, isHalf := true,
                    coord := coordFinalV,
                    biasOrLod := some (((bv.map (evalSymV O mm env irE hist)).map (fun v => v.getD 0 .vUndef)).getD (.vF32 bitsZeroF32)),
                    ddx := none, ddy := none, shadowRef := none }
                by_cases hOut : (outScalar == .float16) = true
                · simp only [hOut, ↓reduceIte, evalSymV, List.map_map, Function.comp_def]
                  refine Eq.trans ?_ (h4Vec _)
                  exact List.map_congr_left (fun lane _ => by
                    have hL := hM lane
                    dsimp only [keyH, coordFinalS, coordFinalV, coord2S, coord2V, baseCoordS, baseCoordV, doProj, needLanes, evalSymV] at hL ⊢
                    try simp only [hShF, Bool.false_eq_true, Bool.false_or, ↓reduceIte] at hL ⊢
                    try exact hL)
                · simp only [hOut, Bool.false_eq_true, ↓reduceIte, evalSymV, List.map_map, Function.comp_def]
                  let f16 := sampleHalfToF32 O
                  have hExt : ∀ lane, evalSymS O mm env irE hist
                      (.un .fpExt (mkSampleSym sd.index (if kind == .lod then .lod else .plain) sd.texType
                        false false true coordFinalS
                        (some ((bv.map (fun v => v.getD 0 sUndef)).getD (sF32 bitsZeroF32))) none none lane)) =
                      f16 ((O.sampleTex keyH).getD lane .vUndef) := by
                    intro lane; simp only [evalSymS, evalSymUnary, hM lane, f16, sampleHalfToF32, keyH]
                    cases (O.sampleTex keyH).getD lane .vUndef <;> rfl
                  have hRhs : (O.sampleTex keyH).map f16 =
                      (List.range 4).map (fun lane => f16 ((O.sampleTex keyH).getD lane .vUndef)) := by
                    rw [← h4Vec keyH, List.map_map]; rfl
                  dsimp only [keyH, coordFinalV, coord2V, baseCoordV, doProj, needLanes, evalSymV] at hRhs hExt
                  simp only [hShF, Bool.false_eq_true, Bool.false_or, ↓reduceIte] at hRhs hExt
                  simp only [Bool.false_or]
                  rw [hRhs]
                  exact List.map_congr_left (fun lane _ => by
                    simpa only [coordFinalS, coordFinalV, coord2S, coord2V, baseCoordS, baseCoordV, doProj, needLanes, hShF, Bool.false_eq_true, Bool.false_or, ↓reduceIte, evalSymV] using hExt lane)
            · simp only [hd, ↓reduceIte, evalSymV, List.map_replicate] at hM ⊢
              simpa only [coordFinalS, coordFinalV, coord2S, coord2V, baseCoordS, baseCoordV, doProj, needLanes, hShF, Bool.false_eq_true, Bool.false_or, ↓reduceIte, evalSymV] using congrArg (List.replicate 4) (hM 0)

private theorem symVWf_symExecIrSample {maxVer : Nat} {mm : MathMode} {cfg : IrModuleCfg}
    {outScalar : ScalarType} {sid : Nat} {kind : SampleKind}
    {cv : SymV} {bv dxv dyv : Option SymV} {proj flip2D : Bool}
    (hcv : symVWf maxVer cv)
    (hbv : ∀ v, bv = some v → symVWf maxVer v)
    (hdx : ∀ v, dxv = some v → symVWf maxVer v)
    (hdy : ∀ v, dyv = some v → symVWf maxVer v) :
    symVWf maxVer (symExecIrSample mm cfg outScalar sid kind cv bv dxv dyv proj flip2D) := by
  unfold symExecIrSample
  cases hs : cfg.samplers[sid]? with
  | none => intro s hs; simp at hs; rcases hs with rfl | rfl | rfl | rfl <;> trivial
  | some sd =>
    dsimp only
    cases hFt : sd.fusedTileSlot with
    | some slot =>
      dsimp only
      by_cases hOut : (outScalar == .float16) = true
      · simp only [hOut, ↓reduceIte]; intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; trivial
      · simp only [hOut, Bool.false_eq_true, ↓reduceIte]; intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; trivial
    | none =>
      let needLanes := if sd.texType == .cube || sd.texType == .volume then 3 else 2
      let doProj := (kind == .project || proj) && (sd.isShadow || sd.texType != .cube)
      let baseCoordS := if doProj then
            (if sd.isShadow then [cv.getD 0 sUndef, cv.getD 1 sUndef, cv.getD 2 sUndef] else cv.take needLanes).map
              fun x => SymS.bin (.fbin .div (mm == .fastMath)) x (cv.getD 3 sUndef)
          else if sd.isShadow then cv.take 2 else cv.take needLanes
      have hBC : symVWf maxVer baseCoordS := by
        dsimp only [baseCoordS]
        by_cases hP : doProj = true
        · simp only [hP, ↓reduceIte]
          intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨x, hx, rfl⟩
          refine ⟨?_, symSWf_getD hcv 3⟩
          by_cases hS : sd.isShadow = true
          · simp only [hS, ↓reduceIte] at hx
            simp only [List.mem_cons, List.not_mem_nil, or_false] at hx
            rcases hx with rfl | rfl | rfl <;> exact symSWf_getD hcv _
          · simp only [hS, Bool.false_eq_true, ↓reduceIte] at hx
            exact hcv x (List.mem_of_mem_take hx)
        · simp only [hP, Bool.false_eq_true, ↓reduceIte]
          by_cases hS : sd.isShadow = true
          · simp only [hS, ↓reduceIte]; exact symVWf_take hcv 2
          · simp only [hS, Bool.false_eq_true, ↓reduceIte]; exact symVWf_take hcv needLanes
      let coord2S := if sd.isShadow then baseCoordS.take 2 else baseCoordS
      have hC2 : symVWf maxVer coord2S := by
        dsimp only [coord2S]
        cases sd.isShadow
        · exact hBC
        · exact symVWf_take hBC 2
      let coordFinalS := if flip2D && (sd.texType == .twoD || sd.texType == .array2D) then
            [coord2S.getD 0 sUndef, .bin (.fbin .sub (mm == .fastMath)) (sF32 bitsOneF32) (coord2S.getD 1 sUndef)] ++ coord2S.drop 2
          else coord2S
      have hCF : symVWf maxVer coordFinalS := by
        dsimp only [coordFinalS]
        cases (flip2D && (sd.texType == .twoD || sd.texType == .array2D))
        · exact hC2
        · intro s hs
          cases List.mem_append.mp hs with
          | inl h =>
            simp only [List.mem_cons, List.not_mem_nil, or_false] at h
            rcases h with rfl | rfl
            · exact symSWf_getD hC2 0
            · exact ⟨trivial, symSWf_getD hC2 1⟩
          | inr hdrop => exact hC2 s (List.mem_of_mem_drop hdrop)
      have hRef : symSWf maxVer (if doProj then baseCoordS.getD 2 (sF32 bitsZeroF32) else if cv.length ≥ 3 then cv.getD 2 (sF32 bitsZeroF32) else sF32 bitsZeroF32) := by
        have hG2 : ∀ (xs : SymV), symVWf maxVer xs → symSWf maxVer (xs.getD 2 (sF32 bitsZeroF32)) := by
          intro xs hxs; rcases getD_mem_or_default xs 2 (sF32 bitsZeroF32) with h | h
          · rw [h]; trivial
          · exact hxs _ h
        cases doProj
        · by_cases hL3 : cv.length ≥ 3
          · simp only [Bool.false_eq_true, ↓reduceIte, hL3]; exact hG2 cv hcv
          · simp only [Bool.false_eq_true, ↓reduceIte, hL3]; trivial
        · simp only [↓reduceIte]; exact hG2 _ hBC
      have hB : symSWf maxVer ((bv.map (fun v => v.getD 0 sUndef)).getD (sF32 bitsZeroF32)) := by
        cases bv with
        | none => trivial
        | some v => exact symSWf_getD (hbv v rfl) 0
      dsimp only
      by_cases hF4 : (kind == .fetch4 && sd.texType == .twoD) = true
      · simp only [hF4, ↓reduceIte]
        intro s hs; simp only [List.mem_cons, List.not_mem_nil, or_false] at hs
        rcases hs with rfl | rfl | rfl | rfl <;>
          exact symSWf_mkSampleSym
            (by intro t ht; simp only [List.mem_cons, List.not_mem_nil, or_false] at ht
                rcases ht with rfl | rfl <;> exact ⟨symSWf_getD hCF _, trivial, trivial⟩)
            (by simp) (by simp) (by simp) (by simp)
      · simp only [hF4, Bool.false_eq_true, ↓reduceIte]
        by_cases hSh : sd.isShadow = true
        · simp only [hSh, ↓reduceIte]
          intro s hs; simp only [List.mem_replicate] at hs; rcases hs with ⟨_, rfl⟩
          exact symSWf_mkSampleSym
            (by simpa only [coordFinalS, coord2S, baseCoordS, doProj, needLanes, hSh, Bool.true_or, Bool.and_true, ↓reduceIte] using hCF)
            (fun b hb => by cases hb; split <;> first | exact hB | exact trivial)
            (fun r hr => by cases hr; dsimp only [symSWf]; simpa only [coordFinalS, coord2S, baseCoordS, doProj, needLanes, hSh, Bool.true_or, Bool.and_true, ↓reduceIte] using hRef)
            (by simp) (by simp)
        · simp only [hSh, Bool.false_eq_true, ↓reduceIte]
          by_cases hGr : (kind == .grad) = true
          · simp only [hGr, ↓reduceIte]
            have hDx : symVWf maxVer ((dxv.getD []).take needLanes) := by
              apply symVWf_take; cases dxv with
              | none => intro _ h; simp at h
              | some v => exact hdx v rfl
            have hDy : symVWf maxVer ((dyv.getD []).take needLanes) := by
              apply symVWf_take; cases dyv with
              | none => intro _ h; simp at h
              | some v => exact hdy v rfl
            have hMk := fun lane => symSWf_mkSampleSym (sid := sd.index) (kind := .grad)
              (tt := sd.texType) (isD := sd.isDepth) (isSh := false) (isHf := sd.isHalf)
              (biasOpt := none) (sRefOpt := none)
              (ddxOpt := some ((dxv.getD []).take needLanes)) (ddyOpt := some ((dyv.getD []).take needLanes))
              (lane := lane) hCF (by simp) (by simp)
              (fun _ h => by injection h with h; subst h; exact hDx)
              (fun _ h => by injection h with h; subst h; exact hDy)
            cases hD : sd.isDepth
            · simp only [Bool.false_eq_true, ↓reduceIte]
              cases hHf : sd.isHalf
              · simp only [Bool.false_eq_true, ↓reduceIte]
                intro s hs; simp only [List.mem_map, List.mem_range] at hs
                rcases hs with ⟨lane, _, rfl⟩
                simpa only [coordFinalS, coord2S, baseCoordS, doProj, needLanes, hSh, hD, hHf, Bool.false_eq_true, Bool.false_or, ↓reduceIte] using hMk lane
              · simp only [↓reduceIte]
                by_cases hOut : (outScalar == .float16) = true
                · simp only [hOut, ↓reduceIte]
                  intro s hs; simp only [List.mem_map, List.mem_range] at hs
                  rcases hs with ⟨lane, _, rfl⟩
                  simpa only [coordFinalS, coord2S, baseCoordS, doProj, needLanes, hSh, hD, hHf, Bool.false_eq_true, Bool.false_or, ↓reduceIte] using hMk lane
                · simp only [hOut, Bool.false_eq_true, ↓reduceIte]
                  intro s hs; simp only [List.mem_map, List.mem_range] at hs
                  rcases hs with ⟨lane, _, rfl⟩
                  dsimp only [symSWf]
                  simpa only [coordFinalS, coord2S, baseCoordS, doProj, needLanes, hSh, hD, hHf, Bool.false_eq_true, Bool.false_or, ↓reduceIte] using hMk lane
            · simp only [↓reduceIte]
              intro s hs; simp only [List.mem_replicate] at hs; rcases hs with ⟨_, rfl⟩
              simpa only [coordFinalS, coord2S, baseCoordS, doProj, needLanes, hSh, hD, Bool.false_eq_true, Bool.false_or, ↓reduceIte] using hMk 0
          · simp only [hGr, Bool.false_eq_true, ↓reduceIte]
            have hMk := fun lane => symSWf_mkSampleSym (sid := sd.index)
              (kind := if kind == .lod then .lod else .plain)
              (tt := sd.texType) (isD := sd.isDepth) (isSh := false) (isHf := sd.isHalf)
              (biasOpt := some ((bv.map (fun v => v.getD 0 sUndef)).getD (sF32 bitsZeroF32)))
              (ddxOpt := none) (ddyOpt := none) (sRefOpt := none) (lane := lane) hCF
              (fun _ h => by injection h with h; subst h; exact hB) (by simp) (by simp) (by simp)
            cases hD : sd.isDepth
            · simp only [Bool.false_eq_true, ↓reduceIte]
              cases hHf : sd.isHalf
              · simp only [Bool.false_eq_true, ↓reduceIte]
                intro s hs; simp only [List.mem_map, List.mem_range] at hs
                rcases hs with ⟨lane, _, rfl⟩
                simpa only [coordFinalS, coord2S, baseCoordS, doProj, needLanes, hSh, hD, hHf, Bool.false_eq_true, Bool.false_or, ↓reduceIte] using hMk lane
              · simp only [↓reduceIte]
                by_cases hOut : (outScalar == .float16) = true
                · simp only [hOut, ↓reduceIte]
                  intro s hs; simp only [List.mem_map, List.mem_range] at hs
                  rcases hs with ⟨lane, _, rfl⟩
                  simpa only [coordFinalS, coord2S, baseCoordS, doProj, needLanes, hSh, hD, hHf, Bool.false_eq_true, Bool.false_or, ↓reduceIte] using hMk lane
                · simp only [hOut, Bool.false_eq_true, ↓reduceIte]
                  intro s hs; simp only [List.mem_map, List.mem_range] at hs
                  rcases hs with ⟨lane, _, rfl⟩
                  dsimp only [symSWf]
                  simpa only [coordFinalS, coord2S, baseCoordS, doProj, needLanes, hSh, hD, hHf, Bool.false_eq_true, Bool.false_or, ↓reduceIte] using hMk lane
            · simp only [↓reduceIte]
              intro s hs; simp only [List.mem_replicate] at hs; rcases hs with ⟨_, rfl⟩
              simpa only [coordFinalS, coord2S, baseCoordS, doProj, needLanes, hSh, hD, Bool.false_eq_true, Bool.false_or, ↓reduceIte] using hMk 0

-- ============================================================================
-- Scratch-Log Well-Formedness & `symExecIrBlock_sound`
-- ============================================================================

def scratchLogWf : List ScratchWrite → Prop
  | [] => True
  | w :: rest =>
    symSWf rest.length w.idx ∧ symSWf rest.length w.v0 ∧ symSWf rest.length w.v1 ∧
    symSWf rest.length w.v2 ∧ symSWf rest.length w.v3 ∧ scratchLogWf rest

def irStateSim (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (m : IrModule) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (symSt : SymIrState) (irSt : IrExecState) : Prop :=
  let hist := (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2
  let ver := symSt.scratchLog.length
  scratchLogWf symSt.scratchLog ∧
  (∀ id sv, symIrLookup symSt.vals id = some sv → symVWf ver sv) ∧
  (∀ id sv, symIrLookup symSt.vals id = some sv → evalSymV O mm env irE hist sv = irSt.vals id) ∧
  (∀ sid idx, hist sid ver idx = irSt.scratches sid idx) ∧
  (∀ sid idx, (irSt.scratches sid idx).length = 4) ∧
  (∀ sid idx lane, svalHasScalar .float32 ((irSt.scratches sid idx).getD lane .vUndef)) ∧
  irEnvWellTyped m irSt.vals ∧
  (∀ id, m.insts[id]? = none → irSt.vals id = []) ∧
  (∀ e ∈ symSt.outputs, symVWf ver e.2) ∧
  symSt.outputs.map (fun e => (e.1, evalSymV O mm env irE hist e.2)) = irSt.outputs ∧
  symSt.discarded = irSt.discarded

theorem evalSymV_symIr_push_scratch (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (w : ScratchWrite) (rest : List ScratchWrite) (v : SymV) (hw : symVWf rest.length v) :
    evalSymV O mm env irE (evalScratchHistory O mm env irE sc0 (w :: rest)).2 v =
    evalSymV O mm env irE (evalScratchHistory O mm env irE sc0 rest).2 v :=
  evalSymV_congr_hist O mm env irE _ _ rest.length
    (fun sid ver idx hle => evalScratchHistory_cons_old O mm env irE sc0 w rest sid ver idx hle) v hw

private theorem evalSymV_rdF32 (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (m : IrModule) (vals : List (Nat × SymV)) (cVals : Nat → VecVal)
    (hMatch : ∀ id sv, symIrLookup vals id = some sv → evalSymV O mm env irE hist sv = cVals id)
    (id : Nat) (sv : SymV)
    (hRd : (symIrLookup vals id).map (fun v =>
      match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float16 => v.map (SymS.un .fpExt)
      | _ => v) = some sv) :
    evalSymV O mm env irE hist sv =
      match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float16 => (cVals id).map (toF32 O)
      | _ => cVals id := by
  cases hl : symIrLookup vals id with
  | none => simp [hl] at hRd
  | some v =>
    simp only [hl, Option.map_some, Option.some.injEq] at hRd; subst hRd
    have hv := hMatch id v hl
    cases m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
    | some st =>
      cases st with
      | float16 =>
        dsimp only; rw [← hv]; simp only [evalSymV, List.map_map, Function.comp_def]
        apply List.map_congr_left; intro s _; simp only [evalSymS]; cases evalSymS O mm env irE hist s <;> rfl
      | _ => exact hv
    | none => exact hv

private theorem symVWf_rdF32 {maxVer : Nat} (m : IrModule) (vals : List (Nat × SymV))
    (hWf : ∀ id sv, symIrLookup vals id = some sv → symVWf maxVer sv)
    (id : Nat) (sv : SymV)
    (hRd : (symIrLookup vals id).map (fun v =>
      match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float16 => v.map (SymS.un .fpExt)
      | _ => v) = some sv) : symVWf maxVer sv := by
  cases hl : symIrLookup vals id with
  | none => simp [hl] at hRd
  | some v =>
    simp only [hl, Option.map_some, Option.some.injEq] at hRd; subst hRd
    have hv := hWf id v hl
    cases m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
    | some st =>
      cases st with
      | float16 => intro s hs; simp at hs; rcases hs with ⟨t, ht, rfl⟩; exact hv t ht
      | _ => exact hv
    | none => exact hv

private theorem evalSymV_rdF16 (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (m : IrModule) (vals : List (Nat × SymV)) (cVals : Nat → VecVal)
    (hMatch : ∀ id sv, symIrLookup vals id = some sv → evalSymV O mm env irE hist sv = cVals id)
    (id : Nat) (sv : SymV)
    (hRd : (symIrLookup vals id).map (fun v =>
      match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float32 => v.map (SymS.un .fpTrunc)
      | _ => v) = some sv) :
    evalSymV O mm env irE hist sv =
      match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float32 => (cVals id).map (toF16 O)
      | _ => cVals id := by
  cases hl : symIrLookup vals id with
  | none => simp [hl] at hRd
  | some v =>
    simp only [hl, Option.map_some, Option.some.injEq] at hRd; subst hRd
    have hv := hMatch id v hl
    cases m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
    | some st =>
      cases st with
      | float32 =>
        dsimp only; rw [← hv]; simp only [evalSymV, List.map_map, Function.comp_def]
        apply List.map_congr_left; intro s _; simp only [evalSymS]; cases evalSymS O mm env irE hist s <;> rfl
      | _ => exact hv
    | none => exact hv

private theorem symVWf_rdF16 {maxVer : Nat} (m : IrModule) (vals : List (Nat × SymV))
    (hWf : ∀ id sv, symIrLookup vals id = some sv → symVWf maxVer sv)
    (id : Nat) (sv : SymV)
    (hRd : (symIrLookup vals id).map (fun v =>
      match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float32 => v.map (SymS.un .fpTrunc)
      | _ => v) = some sv) : symVWf maxVer sv := by
  cases hl : symIrLookup vals id with
  | none => simp [hl] at hRd
  | some v =>
    simp only [hl, Option.map_some, Option.some.injEq] at hRd; subst hRd
    have hv := hWf id v hl
    cases m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
    | some st =>
      cases st with
      | float32 => intro s hs; simp at hs; rcases hs with ⟨t, ht, rfl⟩; exact hv t ht
      | _ => exact hv
    | none => exact hv

private theorem evalFdot2S_congr (O : ExtOracle) {a a' b b' : VecVal} (ha : a = a') (hb : b = b') :
    [evalFdot2S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (b.getD 0 .vUndef) (b.getD 1 .vUndef)] =
    [evalFdot2S O (a'.getD 0 .vUndef) (a'.getD 1 .vUndef) (b'.getD 0 .vUndef) (b'.getD 1 .vUndef)] := by
  subst ha; subst hb; rfl

private theorem evalFdot3S_congr (O : ExtOracle) {a a' b b' : VecVal} (ha : a = a') (hb : b = b') :
    [evalFdot3S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (a.getD 2 .vUndef)
       (b.getD 0 .vUndef) (b.getD 1 .vUndef) (b.getD 2 .vUndef)] =
    [evalFdot3S O (a'.getD 0 .vUndef) (a'.getD 1 .vUndef) (a'.getD 2 .vUndef)
       (b'.getD 0 .vUndef) (b'.getD 1 .vUndef) (b'.getD 2 .vUndef)] := by
  subst ha; subst hb; rfl

private theorem evalFdot4S_congr (O : ExtOracle) {a a' b b' : VecVal} (ha : a = a') (hb : b = b') :
    [evalFdot4S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (a.getD 2 .vUndef) (a.getD 3 .vUndef)
       (b.getD 0 .vUndef) (b.getD 1 .vUndef) (b.getD 2 .vUndef) (b.getD 3 .vUndef)] =
    [evalFdot4S O (a'.getD 0 .vUndef) (a'.getD 1 .vUndef) (a'.getD 2 .vUndef) (a'.getD 3 .vUndef)
       (b'.getD 0 .vUndef) (b'.getD 1 .vUndef) (b'.getD 2 .vUndef) (b'.getD 3 .vUndef)] := by
  subst ha; subst hb; rfl

private theorem evalSymBinary_fbin (O : ExtOracle) (mm : MathMode) (op : FloatBinOp) (fm : Bool) (x y : SVal) :
    evalSymBinary O mm (.fbin op fm) x y = evalFbinS O op fm x y := by
  cases x <;> cases y <;> rfl

private theorem evalCrs_congr (O : ExtOracle) (mm : MathMode) {a a' b b' : VecVal} (ha : a = a') (hb : b = b') :
    [evalSymBinary O mm (.fbin .sub (mm == .fastMath))
       (evalSymBinary O mm (.fbin .mul (mm == .fastMath)) (a.getD 1 .vUndef) (b.getD 2 .vUndef))
       (evalSymBinary O mm (.fbin .mul (mm == .fastMath)) (a.getD 2 .vUndef) (b.getD 1 .vUndef)),
     evalSymBinary O mm (.fbin .sub (mm == .fastMath))
       (evalSymBinary O mm (.fbin .mul (mm == .fastMath)) (a.getD 2 .vUndef) (b.getD 0 .vUndef))
       (evalSymBinary O mm (.fbin .mul (mm == .fastMath)) (a.getD 0 .vUndef) (b.getD 2 .vUndef)),
     evalSymBinary O mm (.fbin .sub (mm == .fastMath))
       (evalSymBinary O mm (.fbin .mul (mm == .fastMath)) (a.getD 0 .vUndef) (b.getD 1 .vUndef))
       (evalSymBinary O mm (.fbin .mul (mm == .fastMath)) (a.getD 1 .vUndef) (b.getD 0 .vUndef)),
     .vF32 bitsZeroF32] =
    [evalFbinS O .sub (mm == .fastMath) (evalFbinS O .mul (mm == .fastMath) (a'.getD 1 .vUndef) (b'.getD 2 .vUndef)) (evalFbinS O .mul (mm == .fastMath) (a'.getD 2 .vUndef) (b'.getD 1 .vUndef)),
     evalFbinS O .sub (mm == .fastMath) (evalFbinS O .mul (mm == .fastMath) (a'.getD 2 .vUndef) (b'.getD 0 .vUndef)) (evalFbinS O .mul (mm == .fastMath) (a'.getD 0 .vUndef) (b'.getD 2 .vUndef)),
     evalFbinS O .sub (mm == .fastMath) (evalFbinS O .mul (mm == .fastMath) (a'.getD 0 .vUndef) (b'.getD 1 .vUndef)) (evalFbinS O .mul (mm == .fastMath) (a'.getD 1 .vUndef) (b'.getD 0 .vUndef)),
     .vF32 bitsZeroF32] := by
  subst ha; subst hb; simp only [evalSymBinary_fbin]

private theorem zipWith_congr {α β γ : Type} (f : α → β → γ) {a a' : List α} {b b' : List β}
    (ha : a = a') (hb : b = b') : List.zipWith f a b = List.zipWith f a' b' := by
  subst ha; subst hb; rfl

private theorem evalCrs16_congr (O : ExtOracle) (mm : MathMode) {a a' b b' : VecVal} (ha : a = a') (hb : b = b') :
    [evalSymBinary O mm (.fbin16 .sub (mm == .fastMath))
       (evalSymBinary O mm (.fbin16 .mul (mm == .fastMath)) (a.getD 1 .vUndef) (b.getD 2 .vUndef))
       (evalSymBinary O mm (.fbin16 .mul (mm == .fastMath)) (a.getD 2 .vUndef) (b.getD 1 .vUndef)),
     evalSymBinary O mm (.fbin16 .sub (mm == .fastMath))
       (evalSymBinary O mm (.fbin16 .mul (mm == .fastMath)) (a.getD 2 .vUndef) (b.getD 0 .vUndef))
       (evalSymBinary O mm (.fbin16 .mul (mm == .fastMath)) (a.getD 0 .vUndef) (b.getD 2 .vUndef)),
     evalSymBinary O mm (.fbin16 .sub (mm == .fastMath))
       (evalSymBinary O mm (.fbin16 .mul (mm == .fastMath)) (a.getD 0 .vUndef) (b.getD 1 .vUndef))
       (evalSymBinary O mm (.fbin16 .mul (mm == .fastMath)) (a.getD 1 .vUndef) (b.getD 0 .vUndef)),
     .vF16 bitsZeroF16] =
    [evalFbin16S O .sub (mm == .fastMath) (evalFbin16S O .mul (mm == .fastMath) (a'.getD 1 .vUndef) (b'.getD 2 .vUndef)) (evalFbin16S O .mul (mm == .fastMath) (a'.getD 2 .vUndef) (b'.getD 1 .vUndef)),
     evalFbin16S O .sub (mm == .fastMath) (evalFbin16S O .mul (mm == .fastMath) (a'.getD 2 .vUndef) (b'.getD 0 .vUndef)) (evalFbin16S O .mul (mm == .fastMath) (a'.getD 0 .vUndef) (b'.getD 2 .vUndef)),
     evalFbin16S O .sub (mm == .fastMath) (evalFbin16S O .mul (mm == .fastMath) (a'.getD 0 .vUndef) (b'.getD 1 .vUndef)) (evalFbin16S O .mul (mm == .fastMath) (a'.getD 1 .vUndef) (b'.getD 0 .vUndef)),
     .vF16 bitsZeroF16] := by
  subst ha; subst hb
  have hf : ∀ op fm x y, evalSymBinary O mm (.fbin16 op fm) x y = evalFbin16S O op fm x y := by
    intro op fm x y; cases x <;> cases y <;> rfl
  simp only [hf]

private theorem evalSymS_symIrBinaryLane_untyped (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : BinaryKind) (lhsTy : ScalarType) (a b : SymS)
    (hNotF16 : ∀ x, evalSymS O mm env irE hist a ≠ .vF16 x)
    (hop : op = .div ∨ op = .min ∨ op = .max ∨ op = .pow ∨ op = .slt ∨ op = .sge ∨ op = .bitAnd ∨ op = .shr) :
    evalSymS O mm env irE hist (symIrBinaryLane mm op lhsTy a b) =
      evalIrBinaryLane O mm op lhsTy (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b) := by
  rcases hop with rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl <;>
    simp only [symIrBinaryLane, evalIrBinaryLane, Bool.false_eq_true, ↓reduceIte, evalSymS, evalSymBinary] <;>
    (cases ha : evalSymS O mm env irE hist a with
     | vF16 x => exact absurd ha (hNotF16 x)
     | vBool _ | vI32 _ | vF32 _ | vUndef => cases evalSymS O mm env irE hist b <;> rfl)

private theorem evalSymS_zipWith_bin_untyped (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : BinaryKind) (lhsTy : ScalarType) (xs ys : SymV)
    (hNotF16 : ∀ x ∈ xs, ∀ w, evalSymS O mm env irE hist x ≠ .vF16 w)
    (hop : op = .div ∨ op = .min ∨ op = .max ∨ op = .pow ∨ op = .slt ∨ op = .sge ∨ op = .bitAnd ∨ op = .shr) :
    evalSymV O mm env irE hist (List.zipWith (symIrBinaryLane mm op lhsTy) xs ys) =
    List.zipWith (evalIrBinaryLane O mm op lhsTy)
      (evalSymV O mm env irE hist xs) (evalSymV O mm env irE hist ys) := by
  induction xs generalizing ys with
  | nil => rfl
  | cons x xr ih =>
    cases ys with
    | nil => rfl
    | cons y yr =>
      simp only [List.zipWith_cons_cons, evalSymV, List.map_cons]
      rw [evalSymS_symIrBinaryLane_untyped O mm env irE hist op lhsTy x y (hNotF16 x (by simp)) hop]
      exact congrArg (List.cons _) (ih yr (fun t ht => hNotF16 t (by simp [ht])))

private theorem evalDp2Add16_congr (O : ExtOracle) (mm : MathMode) {a a' b b' c c' : VecVal}
    (ha : a = a') (hb : b = b') (hc : c = c') :
    [evalSymBinary O mm (.fbin16 .add (mm == .fastMath))
       (evalFdot2S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (b.getD 0 .vUndef) (b.getD 1 .vUndef))
       (c.getD 0 .vUndef)] =
    [evalFbin16S O .add (mm == .fastMath)
       (evalFdot2S O (a'.getD 0 .vUndef) (a'.getD 1 .vUndef) (b'.getD 0 .vUndef) (b'.getD 1 .vUndef))
       (c'.getD 0 .vUndef)] := by
  subst ha; subst hb; subst hc
  cases (evalFdot2S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (b.getD 0 .vUndef) (b.getD 1 .vUndef)) <;>
    cases c.getD 0 .vUndef <;> rfl

private theorem evalDp2Add_congr (O : ExtOracle) (mm : MathMode) {a a' b b' c c' : VecVal}
    (ha : a = a') (hb : b = b') (hc : c = c') :
    [evalSymBinary O mm (.fbin .add (mm == .fastMath))
       (evalFdot2S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (b.getD 0 .vUndef) (b.getD 1 .vUndef))
       (c.getD 0 .vUndef)] =
    [evalFbinS O .add (mm == .fastMath)
       (evalFdot2S O (a'.getD 0 .vUndef) (a'.getD 1 .vUndef) (b'.getD 0 .vUndef) (b'.getD 1 .vUndef))
       (c'.getD 0 .vUndef)] := by
  subst ha; subst hb; subst hc; simp only [evalSymBinary_fbin]

private theorem zipWith3_congr {α β γ δ : Type} (f : α → β → γ → δ)
    {a a' : List α} {b b' : List β} {c c' : List γ}
    (ha : a = a') (hb : b = b') (hc : c = c') :
    zipWith3 f a b c = zipWith3 f a' b' c' := by
  subst ha; subst hb; subst hc; rfl

private theorem writeMaskMergeVec_congr {a a' b b' : VecVal} (mask : Nat)
    (ha : a = a') (hb : b = b') :
    writeMaskMergeVec a b mask = writeMaskMergeVec a' b' mask := by
  subst ha; subst hb; rfl

private theorem symVWf_symZipWith3 {maxVer : Nat} (f : SymS → SymS → SymS → SymS)
    (hf : ∀ x y z, symSWf maxVer x → symSWf maxVer y → symSWf maxVer z → symSWf maxVer (f x y z)) :
    ∀ (xs ys zs : SymV), symVWf maxVer xs → symVWf maxVer ys → symVWf maxVer zs →
      symVWf maxVer (symZipWith3 f xs ys zs)
  | [], _, _, _, _, _, _, hs => by simp [symZipWith3] at hs
  | _ :: _, [], _, _, _, _, _, hs => by simp [symZipWith3] at hs
  | _ :: _, _ :: _, [], _, _, _, _, hs => by simp [symZipWith3] at hs
  | x :: xr, y :: yr, z :: zr, hx, hy, hz, s, hs => by
    simp only [symZipWith3, List.mem_cons] at hs
    rcases hs with rfl | hrest
    · exact hf x y z (hx x (by simp)) (hy y (by simp)) (hz z (by simp))
    · exact symVWf_symZipWith3 f hf xr yr zr
        (fun t ht => hx t (by simp [ht])) (fun t ht => hy t (by simp [ht])) (fun t ht => hz t (by simp [ht])) s hrest

private theorem list_map_filter_fst {α β : Type} (p : Nat → Bool) (f : α → β) :
    ∀ (xs : List (Nat × α)),
      (xs.filter (fun e => p e.1)).map (fun e => (e.1, f e.2)) =
      (xs.map (fun e => (e.1, f e.2))).filter (fun e => p e.1)
  | [] => rfl
  | (k, v) :: rest => by
    simp only [List.filter_cons, List.map_cons]
    cases p k <;> simp [list_map_filter_fst p f rest]

private theorem symExecIrInst_sound_sampleTex (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (m : IrModule) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (symSt : SymIrState) (irSt : IrExecState) (inst : IrInst)
    (sid : Nat) (kind : SampleKind) (coordId : Nat) (biasOpt ddxOpt ddyOpt : Option Nat)
    (proj flip2D : Bool)
    (hSmpLen : ∀ key, (O.sampleTex key).length = 4)
    (hTcLen : ∀ slot, (env.tileColor slot).length = 4)
    (hSymOk : symSt.ok = true)
    (hSim : irStateSim O mm env m irE sc0 symSt irSt)
    (hOk :
      (match
        Option.map (fun (v : SymV) => match m.insts[coordId]?.map (fun x : IrInst => x.ty.scalar) with
          | some .float16 => v.map (SymS.un .fpExt) | _ => v) (symIrLookup symSt.vals coordId),
        (match biasOpt with
          | none => some none
          | some id => (symIrLookup symSt.vals id).map fun (v : SymV) =>
              some (match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
                | some .float16 => v.map (SymS.un .fpExt) | _ => v)),
        (match ddxOpt with
          | none => some none
          | some id => (symIrLookup symSt.vals id).map fun (v : SymV) =>
              some (match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
                | some .float16 => v.map (SymS.un .fpExt) | _ => v)),
        (match ddyOpt with
          | none => some none
          | some id => (symIrLookup symSt.vals id).map fun (v : SymV) =>
              some (match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
                | some .float16 => v.map (SymS.un .fpExt) | _ => v)) with
       | some cv, some bv, some dxv, some dyv =>
         if (if kind == SampleKind.grad then
               match m.toCfg.samplers[sid]? with
               | some sd =>
                 if sd.fusedTileSlot.isSome || sd.isShadow then true
                 else
                   let need := if sd.texType == TexType.cube || sd.texType == TexType.volume then 3 else 2
                   let dxL := ((dxv.getD []).take need).length
                   let dyL := ((dyv.getD []).take need).length
                   dxL > 0 && dxL == dyL
               | none => true
             else true) then
           ({ vals := symIrSet symSt.vals inst.result
                (symExecIrSample mm m.toCfg inst.ty.scalar sid kind cv bv dxv dyv proj flip2D)
              scratchLog := symSt.scratchLog, outputs := symSt.outputs, discarded := symSt.discarded, ok := true } : SymIrState)
         else ({ symSt with ok := false } : SymIrState)
       | _, _, _, _ => ({ symSt with ok := false } : SymIrState)).ok = true)
    (hTy' :
      irEnvWellTyped m
        (setVal irSt.vals inst.result
          (evalIrSampleVal O mm m.toCfg env inst.ty.scalar sid kind
            (match m.insts[coordId]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals coordId).map (toF32 O) | _ => irSt.vals coordId)
            (biasOpt.map fun id => match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id)
            (ddxOpt.map fun id => match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id)
            (ddyOpt.map fun id => match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id)
            proj flip2D)))
    (hDom' :
      ∀ id, m.insts[id]? = none →
        setVal irSt.vals inst.result
          (evalIrSampleVal O mm m.toCfg env inst.ty.scalar sid kind
            (match m.insts[coordId]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals coordId).map (toF32 O) | _ => irSt.vals coordId)
            (biasOpt.map fun id => match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id)
            (ddxOpt.map fun id => match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id)
            (ddyOpt.map fun id => match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id)
            proj flip2D) id = []) :
    irStateSim O mm env m irE sc0
      (match
        Option.map (fun (v : SymV) => match m.insts[coordId]?.map (fun x : IrInst => x.ty.scalar) with
          | some .float16 => v.map (SymS.un .fpExt) | _ => v) (symIrLookup symSt.vals coordId),
        (match biasOpt with
          | none => some none
          | some id => (symIrLookup symSt.vals id).map fun (v : SymV) =>
              some (match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
                | some .float16 => v.map (SymS.un .fpExt) | _ => v)),
        (match ddxOpt with
          | none => some none
          | some id => (symIrLookup symSt.vals id).map fun (v : SymV) =>
              some (match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
                | some .float16 => v.map (SymS.un .fpExt) | _ => v)),
        (match ddyOpt with
          | none => some none
          | some id => (symIrLookup symSt.vals id).map fun (v : SymV) =>
              some (match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
                | some .float16 => v.map (SymS.un .fpExt) | _ => v)) with
       | some cv, some bv, some dxv, some dyv =>
         if (if kind == SampleKind.grad then
               match m.toCfg.samplers[sid]? with
               | some sd =>
                 if sd.fusedTileSlot.isSome || sd.isShadow then true
                 else
                   let need := if sd.texType == TexType.cube || sd.texType == TexType.volume then 3 else 2
                   let dxL := ((dxv.getD []).take need).length
                   let dyL := ((dyv.getD []).take need).length
                   dxL > 0 && dxL == dyL
               | none => true
             else true) then
           ({ vals := symIrSet symSt.vals inst.result
                (symExecIrSample mm m.toCfg inst.ty.scalar sid kind cv bv dxv dyv proj flip2D)
              scratchLog := symSt.scratchLog, outputs := symSt.outputs, discarded := symSt.discarded, ok := true } : SymIrState)
         else ({ symSt with ok := false } : SymIrState)
       | _, _, _, _ => ({ symSt with ok := false } : SymIrState))
      { vals := setVal irSt.vals inst.result
          (evalIrSampleVal O mm m.toCfg env inst.ty.scalar sid kind
            (match m.insts[coordId]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals coordId).map (toF32 O) | _ => irSt.vals coordId)
            (biasOpt.map fun id => match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id)
            (ddxOpt.map fun id => match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id)
            (ddyOpt.map fun id => match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
              | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id)
            proj flip2D)
        scratches := irSt.scratches, outputs := irSt.outputs, discarded := irSt.discarded } := by
  rcases hSim with ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
  let hist := (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2
  let ver := symSt.scratchLog.length
  have hBind : ∀ (resId : Nat) (sv : SymV) (cv : VecVal),
      symVWf ver sv → evalSymV O mm env irE hist sv = cv →
      irEnvWellTyped m (setVal irSt.vals resId cv) →
      (∀ id, m.insts[id]? = none → setVal irSt.vals resId cv id = []) →
      irStateSim O mm env m irE sc0 { symSt with vals := symIrSet symSt.vals resId sv }
        { irSt with vals := setVal irSt.vals resId cv } := by
    intro resId sv cv hsvW hsvE hTyN hDomN
    refine ⟨hLogWf, ?_, ?_, hScEq, hScLen, hScF32, hTyN, hDomN, hOutWf, hOutEq, hDiscEq⟩
    · intro id v hl
      rcases symIrLookup_set_cases symSt.vals resId id sv v hl with ⟨_, rfl⟩ | ⟨_, hOld⟩
      · exact hsvW
      · exact hValsWf id v hOld
    · intro id v hl
      rcases symIrLookup_set_cases symSt.vals resId id sv v hl with ⟨rfl, rfl⟩ | ⟨hne, hOld⟩
      · simpa [setVal] using hsvE
      · simp [setVal, beq_false_of_ne hne, hValsEq id v hOld]
  have hRdWf : ∀ (id : Nat) (v0 : SymV), symIrLookup symSt.vals id = some v0 →
      symVWf ver (match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => v0.map (SymS.un .fpExt) | _ => v0) := by
    intro id v0 hL
    cases hT : m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
    | none => exact hValsWf id v0 hL
    | some s => cases s <;> first | exact hValsWf id v0 hL | (intro u hu; simp at hu; rcases hu with ⟨v, hv, rfl⟩; exact hValsWf id v0 hL v hv)
  have hRdEv : ∀ (id : Nat) (v0 : SymV), symIrLookup symSt.vals id = some v0 →
      evalSymV O mm env irE hist (match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => v0.map (SymS.un .fpExt) | _ => v0) =
      match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id := by
    intro id v0 hL
    cases hT : m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
    | none => exact hValsEq id v0 hL
    | some s => cases s <;> first | exact hValsEq id v0 hL | (dsimp only; rw [← hValsEq id v0 hL]; simp only [evalSymV, List.map_map, Function.comp_def]; apply List.map_congr_left; intro u _; simp only [evalSymS]; cases evalSymS O mm env irE hist u <;> rfl)
  have hCore : ∀ (cv : SymV) (cV : VecVal) (bv dxv dyv : Option SymV) (bV dxV dyV : Option VecVal),
      symVWf ver cv → evalSymV O mm env irE hist cv = cV →
      (∀ v, bv = some v → symVWf ver v) → bv.map (evalSymV O mm env irE hist) = bV →
      (∀ v, dxv = some v → symVWf ver v) → dxv.map (evalSymV O mm env irE hist) = dxV →
      (∀ v, dyv = some v → symVWf ver v) → dyv.map (evalSymV O mm env irE hist) = dyV →
      (if (if kind == .grad then
            match m.toCfg.samplers[sid]? with
            | some sd =>
              if sd.fusedTileSlot.isSome || sd.isShadow then true
              else
                let need := if sd.texType == .cube || sd.texType == .volume then 3 else 2
                let dxL := ((dxv.getD []).take need).length
                let dyL := ((dyv.getD []).take need).length
                dxL > 0 && dxL == dyL
            | none => true
          else true) then
        ({ vals := symIrSet symSt.vals inst.result
             (symExecIrSample mm m.toCfg inst.ty.scalar sid kind cv bv dxv dyv proj flip2D)
           scratchLog := symSt.scratchLog, outputs := symSt.outputs, discarded := symSt.discarded, ok := true } : SymIrState)
       else ({ symSt with ok := false } : SymIrState)).ok = true →
      irEnvWellTyped m
        (setVal irSt.vals inst.result
          (evalIrSampleVal O mm m.toCfg env inst.ty.scalar sid kind cV bV dxV dyV proj flip2D)) →
      (∀ id, m.insts[id]? = none →
        setVal irSt.vals inst.result
          (evalIrSampleVal O mm m.toCfg env inst.ty.scalar sid kind cV bV dxV dyV proj flip2D) id = []) →
      irStateSim O mm env m irE sc0
        (if (if kind == .grad then
              match m.toCfg.samplers[sid]? with
              | some sd =>
                if sd.fusedTileSlot.isSome || sd.isShadow then true
                else
                  let need := if sd.texType == .cube || sd.texType == .volume then 3 else 2
                  let dxL := ((dxv.getD []).take need).length
                  let dyL := ((dyv.getD []).take need).length
                  dxL > 0 && dxL == dyL
              | none => true
            else true) then
          ({ vals := symIrSet symSt.vals inst.result
               (symExecIrSample mm m.toCfg inst.ty.scalar sid kind cv bv dxv dyv proj flip2D)
             scratchLog := symSt.scratchLog, outputs := symSt.outputs, discarded := symSt.discarded, ok := true } : SymIrState)
         else ({ symSt with ok := false } : SymIrState))
        { vals := setVal irSt.vals inst.result
            (evalIrSampleVal O mm m.toCfg env inst.ty.scalar sid kind cV bV dxV dyV proj flip2D)
          scratches := irSt.scratches, outputs := irSt.outputs, discarded := irSt.discarded } := by
    intro cv cV bv dxv dyv bV dxV dyV hCW hCE hBW hBE hDxW hDxE hDyW hDyE hOkC hTyC hDomC
    by_cases hGradOk : (if kind == .grad then
        match m.toCfg.samplers[sid]? with
        | some sd =>
          if sd.fusedTileSlot.isSome || sd.isShadow then true
          else
            let need := if sd.texType == .cube || sd.texType == .volume then 3 else 2
            let dxL := ((dxv.getD []).take need).length
            let dyL := ((dyv.getD []).take need).length
            dxL > 0 && dxL == dyL
        | none => true
      else true) = true
    · simp only [hGradOk, ↓reduceIte]
      have hB := hBind inst.result _ _
        (symVWf_symExecIrSample hCW hBW hDxW hDyW)
        (by rw [evalSymV_symExecIrSample O mm env irE hist m.toCfg inst.ty.scalar sid kind cv bv dxv dyv proj flip2D hSmpLen hTcLen]
            · rw [hCE, hBE, hDxE, hDyE]
            · intro sd hsd hft hsh hgr
              simp only [hgr, beq_self_eq_true, ↓reduceIte, hsd, hft, hsh, Option.isSome_none,
                         Bool.false_or, Bool.false_eq_true, Bool.and_eq_true, decide_eq_true_eq,
                         beq_iff_eq] at hGradOk
              exact hGradOk)
        hTyC hDomC
      simpa only [hSymOk] using hB
    · simp only [hGradOk, Bool.false_eq_true, ↓reduceIte] at hOkC
  cases hC0 : symIrLookup symSt.vals coordId with
  | none => simp [hC0] at hOk
  | some c0 =>
    simp only [hC0, Option.map_some] at hOk ⊢
    have hCVW := hRdWf coordId c0 hC0
    have hCVE := hRdEv coordId c0 hC0
    cases biasOpt with
    | none =>
      cases ddxOpt with
      | none =>
        cases ddyOpt with
        | none => exact hCore _ _ none none none none none none hCVW hCVE (fun _ h => by cases h) rfl (fun _ h => by cases h) rfl (fun _ h => by cases h) rfl hOk hTy' hDom'
        | some dyId =>
          cases hDyL : symIrLookup symSt.vals dyId with
          | none => simp [hDyL] at hOk
          | some dy0 =>
            simp only [hDyL, Option.map_some] at hOk hTy' hDom' ⊢
            exact hCore _ _ none none (some _) none none (some _) hCVW hCVE (fun _ h => by cases h) rfl (fun _ h => by cases h) rfl (fun _ hv => by cases hv; exact hRdWf dyId dy0 hDyL) (congrArg some (hRdEv dyId dy0 hDyL)) hOk hTy' hDom'
      | some dxId =>
        cases hDxL : symIrLookup symSt.vals dxId with
        | none => simp [hDxL] at hOk
        | some dx0 =>
          simp only [hDxL, Option.map_some] at hOk hTy' hDom' ⊢
          cases ddyOpt with
          | none => exact hCore _ _ none (some _) none none (some _) none hCVW hCVE (fun _ h => by cases h) rfl (fun _ hv => by cases hv; exact hRdWf dxId dx0 hDxL) (congrArg some (hRdEv dxId dx0 hDxL)) (fun _ h => by cases h) rfl hOk hTy' hDom'
          | some dyId =>
            cases hDyL : symIrLookup symSt.vals dyId with
            | none => simp [hDyL] at hOk
            | some dy0 =>
              simp only [hDyL, Option.map_some] at hOk hTy' hDom' ⊢
              exact hCore _ _ none (some _) (some _) none (some _) (some _) hCVW hCVE (fun _ h => by cases h) rfl (fun _ hv => by cases hv; exact hRdWf dxId dx0 hDxL) (congrArg some (hRdEv dxId dx0 hDxL)) (fun _ hv => by cases hv; exact hRdWf dyId dy0 hDyL) (congrArg some (hRdEv dyId dy0 hDyL)) hOk hTy' hDom'
    | some bId =>
      cases hBL : symIrLookup symSt.vals bId with
      | none => simp [hBL] at hOk
      | some b0 =>
        simp only [hBL, Option.map_some] at hOk hTy' hDom' ⊢
        cases ddxOpt with
        | none =>
          cases ddyOpt with
          | none => exact hCore _ _ (some _) none none (some _) none none hCVW hCVE (fun _ hv => by cases hv; exact hRdWf bId b0 hBL) (congrArg some (hRdEv bId b0 hBL)) (fun _ h => by cases h) rfl (fun _ h => by cases h) rfl hOk hTy' hDom'
          | some dyId =>
            cases hDyL : symIrLookup symSt.vals dyId with
            | none => simp [hDyL] at hOk
            | some dy0 =>
              simp only [hDyL, Option.map_some] at hOk hTy' hDom' ⊢
              exact hCore _ _ (some _) none (some _) (some _) none (some _) hCVW hCVE (fun _ hv => by cases hv; exact hRdWf bId b0 hBL) (congrArg some (hRdEv bId b0 hBL)) (fun _ h => by cases h) rfl (fun _ hv => by cases hv; exact hRdWf dyId dy0 hDyL) (congrArg some (hRdEv dyId dy0 hDyL)) hOk hTy' hDom'
        | some dxId =>
          cases hDxL : symIrLookup symSt.vals dxId with
          | none => simp [hDxL] at hOk
          | some dx0 =>
            simp only [hDxL, Option.map_some] at hOk hTy' hDom' ⊢
            cases ddyOpt with
            | none => exact hCore _ _ (some _) (some _) none (some _) (some _) none hCVW hCVE (fun _ hv => by cases hv; exact hRdWf bId b0 hBL) (congrArg some (hRdEv bId b0 hBL)) (fun _ hv => by cases hv; exact hRdWf dxId dx0 hDxL) (congrArg some (hRdEv dxId dx0 hDxL)) (fun _ h => by cases h) rfl hOk hTy' hDom'
            | some dyId =>
              cases hDyL : symIrLookup symSt.vals dyId with
              | none => simp [hDyL] at hOk
              | some dy0 =>
                simp only [hDyL, Option.map_some] at hOk hTy' hDom' ⊢
                exact hCore _ _ (some _) (some _) (some _) (some _) (some _) (some _) hCVW hCVE (fun _ hv => by cases hv; exact hRdWf bId b0 hBL) (congrArg some (hRdEv bId b0 hBL)) (fun _ hv => by cases hv; exact hRdWf dxId dx0 hDxL) (congrArg some (hRdEv dxId dx0 hDxL)) (fun _ hv => by cases hv; exact hRdWf dyId dy0 hDyL) (congrArg some (hRdEv dyId dy0 hDyL)) hOk hTy' hDom'

private theorem symExecIrInst_sound_storeScratch_core (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (m : IrModule) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (symSt : SymIrState) (irSt : IrExecState)
    (sid idxId mask : Nat) (iv : SymV) (sv : SymV) (cv : VecVal)
    (hSim : irStateSim O mm env m irE sc0 symSt irSt)
    (hIvW : symVWf symSt.scratchLog.length iv)
    (hIvE : evalSymV O mm env irE (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2 iv = irSt.vals idxId)
    (hSvW : symVWf symSt.scratchLog.length sv)
    (hSvE : evalSymV O mm env irE (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2 sv = cv)
    (hOkS :
      (if mask == 0xf && sv.length != 4 then ({ symSt with ok := false } : SymIrState)
       else
         let cnt := m.toCfg.scratchCounts.getD sid 1
         let cIdxS := symClampI32 mm (iv.getD 0 sUndef) (sI32 0) (sI32 (UInt32.ofNat (cnt - 1)))
         let ver := symSt.scratchLog.length
         let curS := (List.range 4).map fun c => SymS.scratchLoad sid ver cIdxS c
         let merged := if mask == 0xf then sv else symWriteMaskMerge curS sv mask
         { vals := symSt.vals
           scratchLog := { sid := sid, idx := cIdxS
                           v0 := merged.getD 0 sUndef, v1 := merged.getD 1 sUndef
                           v2 := merged.getD 2 sUndef, v3 := merged.getD 3 sUndef } :: symSt.scratchLog
           outputs := symSt.outputs, discarded := symSt.discarded, ok := true }).ok = true)
    (hScTyNew :
      ∀ sid' idx' lane, svalHasScalar .float32
        (((match (irSt.vals idxId).getD 0 .vUndef with
           | .vI32 iw =>
             let cnt := m.toCfg.scratchCounts.getD sid 1
             let cIdx := clampI32Range iw 0 (UInt32.ofNat (cnt - 1))
             let merged := if mask == 0xf then cv else writeMaskMergeVec (irSt.scratches sid cIdx.toNat) cv mask
             ({ vals := irSt.vals, scratches := setScratch irSt.scratches sid cIdx.toNat merged
                outputs := irSt.outputs, discarded := irSt.discarded } : IrExecState)
           | _ => irSt).scratches sid' idx').getD lane .vUndef)) :
    irStateSim O mm env m irE sc0
      (if mask == 0xf && sv.length != 4 then ({ symSt with ok := false } : SymIrState)
       else
         let cnt := m.toCfg.scratchCounts.getD sid 1
         let cIdxS := symClampI32 mm (iv.getD 0 sUndef) (sI32 0) (sI32 (UInt32.ofNat (cnt - 1)))
         let ver := symSt.scratchLog.length
         let curS := (List.range 4).map fun c => SymS.scratchLoad sid ver cIdxS c
         let merged := if mask == 0xf then sv else symWriteMaskMerge curS sv mask
         { vals := symSt.vals
           scratchLog := { sid := sid, idx := cIdxS
                           v0 := merged.getD 0 sUndef, v1 := merged.getD 1 sUndef
                           v2 := merged.getD 2 sUndef, v3 := merged.getD 3 sUndef } :: symSt.scratchLog
           outputs := symSt.outputs, discarded := symSt.discarded, ok := true })
      (match (irSt.vals idxId).getD 0 .vUndef with
       | .vI32 iw =>
         let cnt := m.toCfg.scratchCounts.getD sid 1
         let cIdx := clampI32Range iw 0 (UInt32.ofNat (cnt - 1))
         let merged := if mask == 0xf then cv else writeMaskMergeVec (irSt.scratches sid cIdx.toNat) cv mask
         ({ vals := irSt.vals, scratches := setScratch irSt.scratches sid cIdx.toNat merged
            outputs := irSt.outputs, discarded := irSt.discarded } : IrExecState)
       | _ => irSt) := by
  rcases hSim with ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
  have _ := hScF32
  let hist := (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2
  let ver := symSt.scratchLog.length
  let cIdxS := symClampI32 mm (iv.getD 0 sUndef) (sI32 0)
    (sI32 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1)))
  have hCIdxW : symSWf ver cIdxS := symSWf_symClampI32 (symSWf_getD hIvW 0) (symSWf_leaf _) (symSWf_leaf _)
  let curS := (List.range 4).map fun c => SymS.scratchLoad sid ver cIdxS c
  by_cases hBad : (mask == 0xf && sv.length != 4) = true
  · simp [hBad] at hOkS
  have hNotBad : (mask == 0xf && sv.length != 4) = false := Bool.eq_false_iff.mpr hBad
  simp only [hNotBad, Bool.false_eq_true, ↓reduceIte]
  let mergedS := if mask == 0xf then sv else symWriteMaskMerge curS sv mask
  have hMergedW : symVWf ver mergedS := by
    dsimp only [mergedS]; split
    · exact hSvW
    · exact symVWf_symWriteMaskMerge
        (fun s hs => by simp [curS] at hs; rcases hs with ⟨_, _, rfl⟩; exact ⟨Nat.le_refl ver, hCIdxW⟩)
        hSvW
  let wRec : ScratchWrite :=
    { sid := sid, idx := cIdxS
      v0 := mergedS.getD 0 sUndef, v1 := mergedS.getD 1 sUndef
      v2 := mergedS.getD 2 sUndef, v3 := mergedS.getD 3 sUndef }
  refine ⟨⟨hCIdxW, symSWf_getD hMergedW 0, symSWf_getD hMergedW 1,
           symSWf_getD hMergedW 2, symSWf_getD hMergedW 3, hLogWf⟩,
          ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · intro id v hl; exact symVWf_mono (Nat.le_succ _) (hValsWf id v hl)
  · intro id v hl
    rw [evalSymV_symIr_push_scratch O mm env irE sc0 wRec symSt.scratchLog v (hValsWf id v hl)]
    cases (irSt.vals idxId).getD 0 .vUndef <;> exact hValsEq id v hl
  · intro s' i'
    simp only [evalScratchHistory, List.length_cons]
    rw [evalScratchHistory_fst O mm env irE sc0 symSt.scratchLog]
    have hNotLe : ¬(symSt.scratchLog.length + 1 ≤ symSt.scratchLog.length) := by omega
    simp only [hNotLe, ↓reduceIte, applyScratchStep]
    cases hG0 : (irSt.vals idxId).getD 0 .vUndef with
    | vI32 iw =>
      have hI0 : evalSymS O mm env irE hist (iv.getD 0 sUndef) = .vI32 iw := by
        rw [← evalSymS_getD_map, hIvE, hG0]
      have hCE := evalSymS_symClampI32 O mm env irE hist _ 0 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1)) iw hI0
      dsimp only [hist] at hCE
      simp only [hCE]
      have hCurSc : (fun sid' idx' => hist sid' ver idx') = irSt.scratches := by
        funext a b; exact hScEq a b
      rw [hCurSc]
      by_cases hF : (mask == 0xf) = true
      · have hSv4 : sv.length = 4 := by
          simp only [hF, Bool.true_and, bne_eq_false_iff_eq] at hNotBad; exact hNotBad
        simp only [hF, ↓reduceIte, ← hSvE]
        rw [← evalSymS_getD_map, ← evalSymS_getD_map, ← evalSymS_getD_map, ← evalSymS_getD_map]
        exact congrArg (fun x => setScratch irSt.scratches sid
          (clampI32Range iw 0 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1))).toNat x s' i')
          (vec4_eta (evalSymV_length O mm env irE hist sv ▸ hSv4))
      · simp only [hF, Bool.false_eq_true, ↓reduceIte]
        have hCurE : evalSymV O mm env irE hist curS =
            irSt.scratches sid (clampI32Range iw 0 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1))).toNat := by
          dsimp only [curS]
          rw [show List.range 4 = [0, 1, 2, 3] by decide]
          simp only [evalSymV, List.map_cons, List.map_nil, evalSymS]
          dsimp only [hist, ver, cIdxS]
          simp only [hCE, hScEq]
          exact vec4_eta (hScLen sid _)
        have hMW : evalSymV O mm env irE hist (symWriteMaskMerge curS sv mask) =
            writeMaskMergeVec (irSt.scratches sid (clampI32Range iw 0 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1))).toNat) cv mask := by
          rw [evalSymS_symWriteMaskMerge, hCurE, hSvE]
        rw [← evalSymS_getD_map, ← evalSymS_getD_map, ← evalSymS_getD_map, ← evalSymS_getD_map, hMW]
        exact congrArg (fun x => setScratch irSt.scratches sid
          (clampI32Range iw 0 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1))).toNat x s' i')
          (vec4_eta (show (writeMaskMergeVec _ _ _).length = 4 by simp [writeMaskMergeVec]))
    | vBool _ | vF32 _ | vF16 _ | vUndef =>
      have hI0 : ∀ w, evalSymS O mm env irE hist (iv.getD 0 sUndef) ≠ .vI32 w := by
        rw [← evalSymS_getD_map, hIvE, hG0]; intro w hc; cases hc
      have hCN := evalSymS_symClampI32_nonI32 O mm env irE hist _ 0 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1)) hI0
      simp only
      cases hv : evalSymS O mm env irE hist cIdxS with
      | vI32 u => exact absurd hv (hCN u)
      | vBool _ | vF32 _ | vF16 _ | vUndef => dsimp only; exact hScEq s' i'
  · intro s' i'
    cases (irSt.vals idxId).getD 0 .vUndef with
    | vI32 iw =>
      dsimp only; unfold setScratch; split
      · by_cases hF : (mask == 0xf) = true
        · have hSv4 : sv.length = 4 := by
            simp only [hF, Bool.true_and, bne_eq_false_iff_eq] at hNotBad; exact hNotBad
          simp only [hF, ↓reduceIte, ← hSvE, evalSymV_length, hSv4]
        · simp only [hF, Bool.false_eq_true, ↓reduceIte, writeMaskMergeVec, List.length_map, List.length_range]
      · exact hScLen s' i'
    | _ => exact hScLen s' i'
  · exact hScTyNew
  · cases (irSt.vals idxId).getD 0 .vUndef <;> exact hTy
  · cases (irSt.vals idxId).getD 0 .vUndef <;> exact hDom
  · intro e he; exact symVWf_mono (Nat.le_succ _) (hOutWf e he)
  · have hO : List.map (fun e => (e.1, evalSymV O mm env irE (evalScratchHistory O mm env irE sc0 (wRec :: symSt.scratchLog)).2 e.2)) symSt.outputs = irSt.outputs := by
      rw [← hOutEq]; apply List.map_congr_left; intro e he
      exact congrArg (Prod.mk e.1) (evalSymV_symIr_push_scratch O mm env irE sc0 wRec symSt.scratchLog e.2 (hOutWf e he))
    cases (irSt.vals idxId).getD 0 .vUndef <;> exact hO
  · cases (irSt.vals idxId).getD 0 .vUndef <;> exact hDiscEq

private theorem symExecIrInst_sound_storeScratch (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (m : IrModule) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (symSt : SymIrState) (irSt : IrExecState)
    (sid idxId valId mask : Nat)
    (hSim : irStateSim O mm env m irE sc0 symSt irSt)
    (hOk :
      (if mask == 0 then symSt
       else
         match symIrLookup symSt.vals idxId,
               Option.map (fun v => match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
                 | some .float16 => v.map (SymS.un .fpExt) | _ => v) (symIrLookup symSt.vals valId) with
         | some iv, some vv =>
           if mask == 0xf && vv.length != 4 then ({ symSt with ok := false } : SymIrState)
           else
             let cnt := m.toCfg.scratchCounts.getD sid 1
             let cIdx := symClampI32 mm (iv.getD 0 sUndef) (sI32 0) (sI32 (UInt32.ofNat (cnt - 1)))
             let ver := symSt.scratchLog.length
             let cur := (List.range 4).map fun c => SymS.scratchLoad sid ver cIdx c
             let merged := if mask == 0xf then vv else symWriteMaskMerge cur vv mask
             { vals := symSt.vals
               scratchLog := { sid := sid, idx := cIdx
                               v0 := merged.getD 0 sUndef, v1 := merged.getD 1 sUndef
                               v2 := merged.getD 2 sUndef, v3 := merged.getD 3 sUndef } :: symSt.scratchLog
               outputs := symSt.outputs, discarded := symSt.discarded, ok := true }
         | _, _ => ({ symSt with ok := false } : SymIrState)).ok = true)
    (hScF32' :
      ∀ sid' idx' lane, svalHasScalar .float32
        (((if mask == 0 then irSt
           else
             match (irSt.vals idxId).getD 0 .vUndef with
             | .vI32 iw =>
               let cnt := m.toCfg.scratchCounts.getD sid 1
               let cIdx := clampI32Range iw 0 (UInt32.ofNat (cnt - 1))
               let vv := match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
                 | some .float16 => (irSt.vals valId).map (toF32 O) | _ => irSt.vals valId
               let merged := if mask == 0xf then vv else writeMaskMergeVec (irSt.scratches sid cIdx.toNat) vv mask
               ({ vals := irSt.vals, scratches := setScratch irSt.scratches sid cIdx.toNat merged
                  outputs := irSt.outputs, discarded := irSt.discarded } : IrExecState)
             | _ => irSt).scratches sid' idx').getD lane .vUndef)) :
    irStateSim O mm env m irE sc0
      (if mask == 0 then symSt
       else
         match symIrLookup symSt.vals idxId,
               Option.map (fun v => match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
                 | some .float16 => v.map (SymS.un .fpExt) | _ => v) (symIrLookup symSt.vals valId) with
         | some iv, some vv =>
           if mask == 0xf && vv.length != 4 then ({ symSt with ok := false } : SymIrState)
           else
             let cnt := m.toCfg.scratchCounts.getD sid 1
             let cIdx := symClampI32 mm (iv.getD 0 sUndef) (sI32 0) (sI32 (UInt32.ofNat (cnt - 1)))
             let ver := symSt.scratchLog.length
             let cur := (List.range 4).map fun c => SymS.scratchLoad sid ver cIdx c
             let merged := if mask == 0xf then vv else symWriteMaskMerge cur vv mask
             { vals := symSt.vals
               scratchLog := { sid := sid, idx := cIdx
                               v0 := merged.getD 0 sUndef, v1 := merged.getD 1 sUndef
                               v2 := merged.getD 2 sUndef, v3 := merged.getD 3 sUndef } :: symSt.scratchLog
               outputs := symSt.outputs, discarded := symSt.discarded, ok := true }
         | _, _ => ({ symSt with ok := false } : SymIrState))
      (if mask == 0 then irSt
       else
         match (irSt.vals idxId).getD 0 .vUndef with
         | .vI32 iw =>
           let cnt := m.toCfg.scratchCounts.getD sid 1
           let cIdx := clampI32Range iw 0 (UInt32.ofNat (cnt - 1))
           let vv := match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
             | some .float16 => (irSt.vals valId).map (toF32 O) | _ => irSt.vals valId
           let merged := if mask == 0xf then vv else writeMaskMergeVec (irSt.scratches sid cIdx.toNat) vv mask
           ({ vals := irSt.vals, scratches := setScratch irSt.scratches sid cIdx.toNat merged
              outputs := irSt.outputs, discarded := irSt.discarded } : IrExecState)
         | _ => irSt) := by
  rcases hSim with ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
  let hist := (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2
  let ver := symSt.scratchLog.length
  by_cases hm0 : (mask == 0) = true
  · simp only [hm0, ↓reduceIte]
    exact ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
  · simp only [hm0, Bool.false_eq_true, ↓reduceIte] at hOk hScF32' ⊢
    cases hI : symIrLookup symSt.vals idxId with
    | none => simp [hI] at hOk
    | some iv =>
      cases hV0 : symIrLookup symSt.vals valId with
      | none => simp [hI, hV0] at hOk
      | some v0 =>
        simp only [hI, hV0, Option.map_some] at hOk ⊢
        have hIvW := hValsWf idxId iv hI; have hIvE := hValsEq idxId iv hI
        refine symExecIrInst_sound_storeScratch_core O mm env m irE sc0 symSt irSt sid idxId mask iv _ _
          ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
          hIvW hIvE ?_ ?_ hOk hScF32'
        · cases hT : m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
          | none => exact hValsWf valId v0 hV0
          | some s => cases s <;> first | exact hValsWf valId v0 hV0 | (intro t ht; simp at ht; rcases ht with ⟨u, hu, rfl⟩; exact hValsWf valId v0 hV0 u hu)
        · cases hT : m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
          | none => exact hValsEq valId v0 hV0
          | some s => cases s <;> first | exact hValsEq valId v0 hV0 | (dsimp only; rw [← hValsEq valId v0 hV0]; simp only [evalSymV, List.map_map, Function.comp_def]; apply List.map_congr_left; intro u _; simp only [evalSymS]; cases evalSymS O mm env irE hist u <;> rfl)

private theorem symIrState_ok_true_eq (s : SymIrState) (h : s.ok = true) (v : List (Nat × SymV)) :
    ({ s with vals := v, ok := true } : SymIrState) = { s with vals := v } := by
  cases s; cases h; rfl

private theorem symIrState_setVals_eq (s : SymIrState) (h : s.ok = true) (id : Nat) (v : SymV) :
    ({ vals := symIrSet s.vals id v, scratchLog := s.scratchLog, outputs := s.outputs,
       discarded := s.discarded, ok := true } : SymIrState) =
    { s with vals := symIrSet s.vals id v } := by
  cases s; cases h; rfl

private theorem evalSymV_zipWith_f16 (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : BinaryKind)
    (hOp16 : op = .add ∨ op = .sub ∨ op = .mul ∨ op = .min ∨ op = .max ∨ op = .slt ∨ op = .sge ∨
      op = .eq ∨ op = .ne ∨ op = .gt ∨ op = .ge ∨ op = .lt ∨ op = .le)
    (xs ys : SymV)
    (hX : ∀ x ∈ xs, svalHasScalar .float16 (evalSymS O mm env irE hist x))
    (hY : ∀ y ∈ ys, svalHasScalar .float16 (evalSymS O mm env irE hist y)) :
    evalSymV O mm env irE hist (List.zipWith (fun x y => symIrBinaryLane mm op .float16 x y true) xs ys) =
      List.zipWith (evalIrBinaryLane O mm op .float16) (evalSymV O mm env irE hist xs) (evalSymV O mm env irE hist ys) := by
  induction xs generalizing ys with
  | nil => rfl
  | cons x xr ih =>
    cases ys with
    | nil => rfl
    | cons y yr =>
      simp only [List.zipWith_cons_cons, evalSymV, List.map_cons]
      rw [evalSymS_symIrBinaryLane_f16 O hL mm env irE hist op hOp16 x y (hX x (by simp)) (hY y (by simp))]
      exact congrArg (List.cons _) (ih yr (fun t ht => hX t (by simp [ht])) (fun t ht => hY t (by simp [ht])))

private theorem evalSymV_zipWith_f32 (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : BinaryKind) (lhsTy : ScalarType) (xs ys : SymV)
    (hX : ∀ x ∈ xs, svalHasScalar (postF32 lhsTy) (evalSymS O mm env irE hist x))
    (hY : ∀ y ∈ ys, svalHasScalar (postF32 lhsTy) (evalSymS O mm env irE hist y)) :
    evalSymV O mm env irE hist (List.zipWith (fun x y => symIrBinaryLane mm op lhsTy x y false) xs ys) =
      List.zipWith (evalIrBinaryLane O mm op lhsTy) (evalSymV O mm env irE hist xs) (evalSymV O mm env irE hist ys) := by
  induction xs generalizing ys with
  | nil => rfl
  | cons x xr ih =>
    cases ys with
    | nil => rfl
    | cons y yr =>
      simp only [List.zipWith_cons_cons, evalSymV, List.map_cons]
      rw [evalSymS_symIrBinaryLane O hL mm env irE hist op lhsTy x y (hX x (by simp)) (hY y (by simp))]
      exact congrArg (List.cons _) (ih yr (fun t ht => hX t (by simp [ht])) (fun t ht => hY t (by simp [ht])))

private theorem evalSymV_zipWith3_f16 (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : TernaryKind)
    (hOp : op = .mad ∨ op = .lrp ∨ op = .cmp ∨ op = .cnd)
    (xs ys zs : SymV)
    (hX : ∀ x ∈ xs, svalHasScalar .float16 (evalSymS O mm env irE hist x)) :
    evalSymV O mm env irE hist (symZipWith3 (fun x y z => symIrTernaryLane mm op x y z true) xs ys zs) =
      zipWith3 (evalIrTernaryLane O mm op)
        (evalSymV O mm env irE hist xs) (evalSymV O mm env irE hist ys) (evalSymV O mm env irE hist zs) := by
  induction xs generalizing ys zs with
  | nil => rfl
  | cons x xr ih =>
    cases ys with
    | nil => rfl
    | cons y yr =>
      cases zs with
      | nil => rfl
      | cons z zr =>
        simp only [symZipWith3, zipWith3, evalSymV, List.map_cons]
        rw [evalSymS_symIrTernaryLane_f16 O hL mm env irE hist op x y z (hX x (by simp)) hOp]
        exact congrArg (List.cons _) (ih yr zr (fun t ht => hX t (by simp [ht])))

private theorem evalSymV_zipWith3_f32 (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (op : TernaryKind) (xs ys zs : SymV)
    (hX : ∀ x ∈ xs, ∀ w, evalSymS O mm env irE hist x ≠ .vF16 w) :
    evalSymV O mm env irE hist (symZipWith3 (fun x y z => symIrTernaryLane mm op x y z false) xs ys zs) =
      zipWith3 (evalIrTernaryLane O mm op)
        (evalSymV O mm env irE hist xs) (evalSymV O mm env irE hist ys) (evalSymV O mm env irE hist zs) := by
  induction xs generalizing ys zs with
  | nil => rfl
  | cons x xr ih =>
    cases ys with
    | nil => rfl
    | cons y yr =>
      cases zs with
      | nil => rfl
      | cons z zr =>
        simp only [symZipWith3, zipWith3, evalSymV, List.map_cons]
        rw [evalSymS_symIrTernaryLane O hL mm env irE hist op x y z (hX x (by simp))]
        exact congrArg (List.cons _) (ih yr zr (fun t ht => hX t (by simp [ht])))

private theorem symExecIrInst_binaryZip_eq (mm : MathMode) (m : IrModule)
    (symSt : SymIrState) (instIdx : Nat) (inst : IrInst) (op : BinaryKind) (lhs rhs : Nat)
    (a0 b0 : SymV)
    (hi : m.insts[instIdx]? = some inst) (hd : inst.dead = false)
    (hSymOk : symSt.ok = true) (hp : inst.payload = .binaryOp op lhs rhs)
    (hNotSpec : op ≠ .dp2 ∧ op ≠ .dp3 ∧ op ≠ .dp4 ∧ op ≠ .crs)
    (hA0 : symIrLookup symSt.vals lhs = some a0) (hB0 : symIrLookup symSt.vals rhs = some b0) :
    let useF16 := (inst.ty.scalar == .float16) ||
      ((op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le) &&
       (irScalarOf m lhs == .float16 && irScalarOf m rhs == .float16))
    let av := match m.insts[lhs]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float16 => a0.map (SymS.un .fpExt) | _ => a0
    let bv := match m.insts[rhs]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float16 => b0.map (SymS.un .fpExt) | _ => b0
    symExecIrInst mm m symSt instIdx =
      { symSt with
        vals := symIrSet symSt.vals inst.result
          (List.zipWith (fun x y => symIrBinaryLane mm op (irScalarOf m lhs) x y useF16)
            (if useF16 then a0 else av) (if useF16 then b0 else bv)) } := by
  intro useF16 av bv
  unfold symExecIrInst
  simp only [hi, hd, hSymOk, Bool.not_true, Bool.false_eq_true, ↓reduceIte, hp,
    Option.map_map, Function.comp_def]
  have hUseEq : (inst.ty.scalar == .float16 ||
      (op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le) &&
        (m.insts[lhs]?.map (fun x : IrInst => x.ty.scalar)).getD .float32 == .float16 &&
        (m.insts[rhs]?.map (fun x : IrInst => x.ty.scalar)).getD .float32 == .float16) = useF16 := by
    simp only [useF16, irScalarOf, Option.map_map, Function.comp_def, Bool.and_assoc]
  cases op with
  | dp2 => exact (hNotSpec.1 rfl).elim
  | dp3 => exact (hNotSpec.2.1 rfl).elim
  | dp4 => exact (hNotSpec.2.2.1 rfl).elim
  | crs => exact (hNotSpec.2.2.2 rfl).elim
  | div | min | max | pow | slt | sge | eq | ne | gt | ge | lt | le
  | bitAnd | shr | add | sub | mul | and | or =>
    by_cases hU : useF16 = true
    · simp only [hUseEq, hU, ↓reduceIte, hA0, hB0, symIrState_setVals_eq symSt hSymOk,
        irScalarOf, Option.map_map, Function.comp_def]
    · have hUF : useF16 = false := Bool.eq_false_iff.mpr hU
      simp only [hUseEq, hUF, Bool.false_eq_true, ↓reduceIte, hA0, hB0, Option.map_some,
        symIrState_setVals_eq symSt hSymOk, irScalarOf, Option.map_map, Function.comp_def, av, bv]
      cases hL : m.insts[lhs]?.map (fun x : IrInst => x.ty.scalar) with
      | none =>
        cases hR : m.insts[rhs]?.map (fun x : IrInst => x.ty.scalar) with
        | none => rfl | some sr => cases sr <;> rfl
      | some sl =>
        cases sl <;> cases hR : m.insts[rhs]?.map (fun x : IrInst => x.ty.scalar) with
        | none => rfl | some sr => cases sr <;> rfl

private theorem evalIrInst_binaryZip_eq (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (prevBb instIdx : Nat) (irSt : IrExecState)
    (inst : IrInst) (op : BinaryKind) (lhs rhs : Nat)
    (hi : m.insts[instIdx]? = some inst) (hd : inst.dead = false)
    (hp : inst.payload = .binaryOp op lhs rhs)
    (hNotSpec : op ≠ .dp2 ∧ op ≠ .dp3 ∧ op ≠ .dp4 ∧ op ≠ .crs) :
    let useF16 := (inst.ty.scalar == .float16) ||
      ((op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le) &&
       (irScalarOf m lhs == .float16 && irScalarOf m rhs == .float16))
    let av := match m.insts[lhs]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float16 => (irSt.vals lhs).map (toF32 O) | _ => irSt.vals lhs
    let bv := match m.insts[rhs]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float16 => (irSt.vals rhs).map (toF32 O) | _ => irSt.vals rhs
    evalIrInst O mm m env prevBb irSt instIdx =
      { irSt with
        vals := setVal irSt.vals inst.result
          (List.zipWith (evalIrBinaryLane O mm op (irScalarOf m lhs))
            (if useF16 then irSt.vals lhs else av) (if useF16 then irSt.vals rhs else bv)) } := by
  intro useF16 av bv
  unfold evalIrInst
  simp only [hi, hd, Bool.false_eq_true, ↓reduceIte]
  unfold evalIrInstNonPhi
  simp only [hp, Option.map_map, Function.comp_def]
  have hUseEq : (inst.ty.scalar == .float16 ||
      (op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le) &&
        (m.insts[lhs]?.map (fun x : IrInst => x.ty.scalar)).getD .float32 == .float16 &&
        (m.insts[rhs]?.map (fun x : IrInst => x.ty.scalar)).getD .float32 == .float16) = useF16 := by
    simp only [useF16, irScalarOf, Option.map_map, Function.comp_def, Bool.and_assoc]
  cases op with
  | dp2 => exact (hNotSpec.1 rfl).elim
  | dp3 => exact (hNotSpec.2.1 rfl).elim
  | dp4 => exact (hNotSpec.2.2.1 rfl).elim
  | crs => exact (hNotSpec.2.2.2 rfl).elim
  | div | min | max | pow | slt | sge | eq | ne | gt | ge | lt | le
  | bitAnd | shr | add | sub | mul | and | or =>
    by_cases hU : useF16 = true
    · simp only [hUseEq, hU, ↓reduceIte, irScalarOf, Option.map_map, Function.comp_def]
    · have hUF : useF16 = false := Bool.eq_false_iff.mpr hU
      simp only [hUseEq, hUF, Bool.false_eq_true, ↓reduceIte, irScalarOf, Option.map_map,
        Function.comp_def, av, bv]
      cases hL : m.insts[lhs]?.map (fun x : IrInst => x.ty.scalar) with
      | none =>
        cases hR : m.insts[rhs]?.map (fun x : IrInst => x.ty.scalar) with
        | none => rfl | some sr => cases sr <;> rfl
      | some sl =>
        cases sl <;> cases hR : m.insts[rhs]?.map (fun x : IrInst => x.ty.scalar) with
        | none => rfl | some sr => cases sr <;> rfl

private theorem binaryPayload_ok_of_inst (m : IrModule) (inst : IrInst) (op : BinaryKind)
    (lhs rhs : Nat) :
    inst.payload = .binaryOp op lhs rhs →
    instPayloadTypeOk m inst = true →
    (match op with
      | .dp2 | .dp3 | .dp4 | .crs | .min | .max | .slt | .sge =>
        inst.ty.scalar == .float32 || (inst.ty.scalar == .float16 && irScalarOf m lhs == .float16 && irScalarOf m rhs == .float16)
      | .div | .pow => inst.ty.scalar == .float32
      | .eq | .ne | .gt | .ge | .lt | .le =>
        inst.ty.scalar == .bool && ((irScalarOf m lhs == .float16 && irScalarOf m rhs == .float16) || scalarCompat (postF32 (irScalarOf m lhs)) (postF32 (irScalarOf m rhs)))
      | .add | .sub | .mul =>
        (inst.ty.scalar == .float16 && irScalarOf m lhs == .float16 && irScalarOf m rhs == .float16) ||
          (scalarCompat (postF32 (irScalarOf m lhs)) (postF32 (irScalarOf m rhs)) && scalarCompat inst.ty.scalar (postF32 (irScalarOf m lhs)))
      | .and | .or => scalarCompat (postF32 (irScalarOf m lhs)) (postF32 (irScalarOf m rhs)) && scalarCompat inst.ty.scalar (postF32 (irScalarOf m lhs))
      | .bitAnd | .shr => inst.ty.scalar == .int32 || inst.ty.scalar == .uint32) = true := by
  intro hp hP; unfold instPayloadTypeOk at hP; rw [hp] at hP; cases op <;> exact hP

private theorem symExecIrInst_sound_binaryZip (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (m : IrModule) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (hTypeWf : checkIrTypeWf m = true)
    (hEnv : envWellTyped O m.toCfg env)
    (prevBb instIdx : Nat) (symSt : SymIrState) (irSt : IrExecState)
    (inst : IrInst) (op : BinaryKind) (lhs rhs : Nat) (a0 b0 : SymV)
    (hSim : irStateSim O mm env m irE sc0 symSt irSt)
    (hi : m.insts[instIdx]? = some inst) (hd : inst.dead = false)
    (hSymOk : symSt.ok = true) (hp : inst.payload = .binaryOp op lhs rhs)
    (hNotSpec : op ≠ .dp2 ∧ op ≠ .dp3 ∧ op ≠ .dp4 ∧ op ≠ .crs)
    (hA0 : symIrLookup symSt.vals lhs = some a0) (hB0 : symIrLookup symSt.vals rhs = some b0) :
    irStateSim O mm env m irE sc0 (symExecIrInst mm m symSt instIdx)
      (evalIrInst O mm m env prevBb irSt instIdx) := by
  have hTyPres := evalIrInst_preserves_typeWf O mm env m hTypeWf hEnv prevBb instIdx irSt
  have ⟨_, hPayOk⟩ := checkIrTypeWf_at hTypeWf hi hd
  rcases hSim with ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
  have ⟨hTy', hDom', _⟩ := hTyPres hTy hDom hScF32
  let hist := (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2
  let ver := symSt.scratchLog.length
  have hBind : ∀ (resId : Nat) (sv : SymV) (cv : VecVal),
      symVWf ver sv → evalSymV O mm env irE hist sv = cv →
      irEnvWellTyped m (setVal irSt.vals resId cv) →
      (∀ id, m.insts[id]? = none → setVal irSt.vals resId cv id = []) →
      irStateSim O mm env m irE sc0 { symSt with vals := symIrSet symSt.vals resId sv }
        { irSt with vals := setVal irSt.vals resId cv } := by
    intro resId sv cv hsvW hsvE hTyN hDomN
    refine ⟨hLogWf, ?_, ?_, hScEq, hScLen, hScF32, hTyN, hDomN, hOutWf, hOutEq, hDiscEq⟩
    · intro id v hl
      rcases symIrLookup_set_cases symSt.vals resId id sv v hl with ⟨_, rfl⟩ | ⟨_, hOld⟩
      · exact hsvW
      · exact hValsWf id v hOld
    · intro id v hl
      rcases symIrLookup_set_cases symSt.vals resId id sv v hl with ⟨rfl, rfl⟩ | ⟨hne, hOld⟩
      · simpa [setVal] using hsvE
      · simp [setVal, beq_false_of_ne hne, hValsEq id v hOld]
  have hZipWf : ∀ (is16 : Bool) (xs ys : SymV),
      symVWf ver xs → symVWf ver ys →
      symVWf ver (List.zipWith (fun x y => symIrBinaryLane mm op (irScalarOf m lhs) x y is16) xs ys) := by
    intro is16 xs ys hx hy s hs
    rcases mem_zipWith_of_mem hs with ⟨x, hxm, y, hym, rfl⟩
    have hxw := hx x hxm; have hyw := hy y hym
    cases op <;> simp only [symIrBinaryLane] <;>
      repeat (first | exact ⟨hxw, hyw⟩ | exact trivial | exact symSWf_mkFmul hxw hyw
                    | (unfold mkFsub; split <;> first | exact hyw | exact ⟨hxw, hyw⟩)
                    | (unfold mkFsub16; split <;> first | exact hyw | exact ⟨hxw, hyw⟩)
                    | split)
  have hRaw := svalHasScalar_getD_raw m irSt.vals hTy hDom
  have hRd' := svalHasScalar_getD_rdF32 O m irSt.vals hTy hDom
  have hElemRaw : ∀ (id : Nat) (xs : SymV),
      evalSymV O mm env irE hist xs = irSt.vals id →
      ∀ x ∈ xs, svalHasScalar (irScalarOf m id) (evalSymS O mm env irE hist x) := by
    intro id xs hEv x hx
    rcases List.getElem_of_mem hx with ⟨k, hk, rfl⟩
    have hEqK := evalSymS_getD_map O mm env irE hist xs k
    rw [hEv, show xs.getD k sUndef = xs[k] by simp [List.getD, List.getElem?_eq_getElem hk]] at hEqK
    rw [← hEqK]; exact hRaw id k
  have hElem : ∀ (id : Nat) (xs : SymV),
      evalSymV O mm env irE hist xs =
        (match m.insts[id]?.map (fun z : IrInst => z.ty.scalar) with
         | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id) →
      ∀ x ∈ xs, svalHasScalar (postF32 (irScalarOf m id)) (evalSymS O mm env irE hist x) := by
    intro id xs hEv x hx
    rcases List.getElem_of_mem hx with ⟨k, hk, rfl⟩
    have hEqK := evalSymS_getD_map O mm env irE hist xs k
    rw [hEv, show xs.getD k sUndef = xs[k] by simp [List.getD, List.getElem?_eq_getElem hk]] at hEqK
    rw [← hEqK]
    have hR := hRd' id k; simp only [Option.map_map, Function.comp_def] at hR
    cases hT : m.insts[id]?.map (fun z : IrInst => z.ty.scalar) with
    | none => simpa [hT] using hR
    | some s => cases s <;> simpa [hT] using hR
  have hPayB := binaryPayload_ok_of_inst m inst op lhs rhs hp hPayOk
  have hSymEq := symExecIrInst_binaryZip_eq mm m symSt instIdx inst op lhs rhs a0 b0 hi hd hSymOk hp hNotSpec hA0 hB0
  have hIrEq := evalIrInst_binaryZip_eq O mm m env prevBb instIdx irSt inst op lhs rhs hi hd hp hNotSpec
  dsimp only at hSymEq hIrEq
  rw [hIrEq] at hTy' hDom' ⊢
  rw [hSymEq]
  by_cases hU : ((inst.ty.scalar == .float16) ||
    ((op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le) &&
     (irScalarOf m lhs == .float16 && irScalarOf m rhs == .float16))) = true
  · have ⟨hOp16, hL16, hR16⟩ := binaryPayload_useF16_info op (irScalarOf m lhs) (irScalarOf m rhs) inst.ty.scalar hNotSpec hU (by cases op <;> exact hPayB)
    simp only [hU, ↓reduceIte] at hTy' hDom' ⊢
    apply hBind inst.result _ _ (hZipWf true a0 b0 (hValsWf lhs a0 hA0) (hValsWf rhs b0 hB0)) _ hTy' hDom'
    have hA16 := hElemRaw lhs a0 (hValsEq lhs a0 hA0)
    have hB16 := hElemRaw rhs b0 (hValsEq rhs b0 hB0)
    rw [hL16] at hA16 ⊢
    rw [hR16] at hB16
    exact (evalSymV_zipWith_f16 O hL mm env irE hist op hOp16 a0 b0 hA16 hB16).trans
      (zipWith_congr _ (hValsEq lhs a0 hA0) (hValsEq rhs b0 hB0))
  · have hUF : ((inst.ty.scalar == .float16) ||
      ((op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le) &&
       (irScalarOf m lhs == .float16 && irScalarOf m rhs == .float16))) = false := Bool.eq_false_iff.mpr hU
    have hCompOr := binaryPayload_compat_info op (irScalarOf m lhs) (irScalarOf m rhs) inst.ty.scalar hUF (by cases op <;> exact hPayB)
    simp only [hUF, Bool.false_eq_true, ↓reduceIte] at hTy' hDom' ⊢
    let av := match m.insts[lhs]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float16 => a0.map (SymS.un .fpExt) | _ => a0
    let bv := match m.insts[rhs]?.map (fun x : IrInst => x.ty.scalar) with
      | some .float16 => b0.map (SymS.un .fpExt) | _ => b0
    have hAvW := symVWf_rdF32 m symSt.vals hValsWf lhs av (by simp [hA0, av])
    have hBvW := symVWf_rdF32 m symSt.vals hValsWf rhs bv (by simp [hB0, bv])
    have hAOk := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq lhs av (by simp [hA0, av])
    have hBOk := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq rhs bv (by simp [hB0, bv])
    apply hBind inst.result _ _ (hZipWf false av bv hAvW hBvW) _ hTy' hDom'
    rcases hCompOr with hUnt | hComp
    · refine (evalSymS_zipWith_bin_untyped O mm env irE hist op (irScalarOf m lhs) av bv
        (fun x hx => svalHasScalar_not_vF16 (hElem lhs av hAOk x hx)) ?_).trans (zipWith_congr _ hAOk hBOk)
      rcases hUnt with h | h | h | h | h | h | h | h | h | h | h | h <;>
        first | exact (hNotSpec.1 h).elim | exact (hNotSpec.2.1 h).elim
              | exact (hNotSpec.2.2.1 h).elim | exact (hNotSpec.2.2.2 h).elim | simp [h]
    · have hAOk' := hElem lhs av hAOk
      have hBOk' : ∀ y ∈ bv, svalHasScalar (postF32 (irScalarOf m lhs)) (evalSymS O mm env irE hist y) :=
        fun y hy => svalHasScalar_compat hComp (hElem rhs bv hBOk y hy)
      exact (evalSymV_zipWith_f32 O hL mm env irE hist op (irScalarOf m lhs) av bv hAOk' hBOk').trans
        (zipWith_congr _ hAOk hBOk)

private theorem symExecIrInst_sound_ternaryAlu (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (m : IrModule) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (hTypeWf : checkIrTypeWf m = true)
    (hEnv : envWellTyped O m.toCfg env)
    (prevBb instIdx : Nat) (symSt : SymIrState) (irSt : IrExecState)
    (inst : IrInst) (top : TernaryKind) (aId bId cId : Nat) (a0 b0 c0 : SymV)
    (hSim : irStateSim O mm env m irE sc0 symSt irSt)
    (hi : m.insts[instIdx]? = some inst) (hd : inst.dead = false)
    (hSymOk : symSt.ok = true) (hpt : inst.payload = .ternaryOp top aId bId cId)
    (hOpT : top = .mad ∨ top = .lrp ∨ top = .cmp ∨ top = .cnd)
    (hA0 : symIrLookup symSt.vals aId = some a0)
    (hB0 : symIrLookup symSt.vals bId = some b0)
    (hC0 : symIrLookup symSt.vals cId = some c0) :
    irStateSim O mm env m irE sc0 (symExecIrInst mm m symSt instIdx)
      (evalIrInst O mm m env prevBb irSt instIdx) := by
  have hTyPres := evalIrInst_preserves_typeWf O mm env m hTypeWf hEnv prevBb instIdx irSt
  have ⟨_, hPayOk⟩ := checkIrTypeWf_at hTypeWf hi hd
  rcases hSim with ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
  have ⟨hTyB, hDomB, _⟩ := hTyPres hTy hDom hScF32
  let hist := (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2
  let ver := symSt.scratchLog.length
  have hBind : ∀ (resId : Nat) (sv : SymV) (cv : VecVal),
      symVWf ver sv → evalSymV O mm env irE hist sv = cv →
      irEnvWellTyped m (setVal irSt.vals resId cv) →
      (∀ id, m.insts[id]? = none → setVal irSt.vals resId cv id = []) →
      irStateSim O mm env m irE sc0 { symSt with vals := symIrSet symSt.vals resId sv }
        { irSt with vals := setVal irSt.vals resId cv } := by
    intro resId sv cv hsvW hsvE hTyN hDomN
    refine ⟨hLogWf, ?_, ?_, hScEq, hScLen, hScF32, hTyN, hDomN, hOutWf, hOutEq, hDiscEq⟩
    · intro id v hl
      rcases symIrLookup_set_cases symSt.vals resId id sv v hl with ⟨_, rfl⟩ | ⟨_, hOld⟩
      · exact hsvW
      · exact hValsWf id v hOld
    · intro id v hl
      rcases symIrLookup_set_cases symSt.vals resId id sv v hl with ⟨rfl, rfl⟩ | ⟨hne, hOld⟩
      · simpa [setVal] using hsvE
      · simp [setVal, beq_false_of_ne hne, hValsEq id v hOld]
  have hRaw := svalHasScalar_getD_raw m irSt.vals hTy hDom
  have hRd' := svalHasScalar_getD_rdF32 O m irSt.vals hTy hDom
  have hZipWfT : ∀ (is16 : Bool) (xs ys zs : SymV),
      symVWf ver xs → symVWf ver ys → symVWf ver zs →
      symVWf ver (symZipWith3 (fun x y z => symIrTernaryLane mm top x y z is16) xs ys zs) := by
    intro is16 xs ys zs hx hy hz
    exact symVWf_symZipWith3 _
      (fun x y z hxw hyw hzw => by
        rcases hOpT with rfl | rfl | rfl | rfl <;> unfold symIrTernaryLane <;> dsimp only <;>
        repeat (first | exact symSWf_mkFma hxw hyw hzw | exact symSWf_mkFma16 hxw hyw hzw
                      | exact ⟨hxw, hyw, hzw⟩ | exact ⟨hxw, trivial⟩ | exact trivial | split))
      xs ys zs hx hy hz
  unfold symExecIrInst
  unfold evalIrInst at hTyB hDomB ⊢
  simp only [hi, hd, hSymOk, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hTyB hDomB ⊢
  unfold evalIrInstNonPhi at hTyB hDomB ⊢
  simp only [hpt, Option.map_map, Function.comp_def] at hTyB hDomB ⊢
  by_cases h16 : (inst.ty.scalar == .float16) = true
  · have hSc16 : inst.ty.scalar = .float16 := eq_of_beq h16
    have hA16Ty : irScalarOf m aId = .float16 := by
      have hPT : instPayloadTypeOk m inst = true := hPayOk
      rw [instPayloadTypeOk, hpt] at hPT
      rcases hOpT with rfl | rfl | rfl | rfl <;>
        exact (show (irScalarOf m aId = .float16 ∧ irScalarOf m bId = .float16) ∧
          irScalarOf m cId = .float16 by simpa [hSc16] using hPT).1.1
    have hA16E : ∀ x ∈ a0, svalHasScalar .float16 (evalSymS O mm env irE hist x) := by
      intro x hx; rcases List.getElem_of_mem hx with ⟨k, hk, rfl⟩
      have hEqK := evalSymS_getD_map O mm env irE hist a0 k
      rw [hValsEq aId a0 hA0, show a0.getD k sUndef = a0[k] by simp [List.getD, List.getElem?_eq_getElem hk]] at hEqK
      rw [← hEqK]; have h := hRaw aId k; rw [hA16Ty] at h; exact h
    have hEvT16 := (evalSymV_zipWith3_f16 O hL mm env irE hist top hOpT a0 b0 c0 hA16E).trans
      (zipWith3_congr _ (hValsEq aId a0 hA0) (hValsEq bId b0 hB0) (hValsEq cId c0 hC0))
    have hWfT16 := hZipWfT true a0 b0 c0 (hValsWf aId a0 hA0) (hValsWf bId b0 hB0) (hValsWf cId c0 hC0)
    rcases hOpT with rfl | rfl | rfl | rfl <;>
      (simp only [h16, ↓reduceIte, hA0, hB0, hC0] at hTyB hDomB ⊢
       exact hBind inst.result _ _ hWfT16 hEvT16 hTyB hDomB)
  · let av := match m.insts[aId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => a0.map (SymS.un .fpExt) | _ => a0
    let bv := match m.insts[bId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => b0.map (SymS.un .fpExt) | _ => b0
    let cv := match m.insts[cId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => c0.map (SymS.un .fpExt) | _ => c0
    have hAvW := symVWf_rdF32 m symSt.vals hValsWf aId av (by simp [hA0, av])
    have hBvW := symVWf_rdF32 m symSt.vals hValsWf bId bv (by simp [hB0, bv])
    have hCvW := symVWf_rdF32 m symSt.vals hValsWf cId cv (by simp [hC0, cv])
    have hAvE := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq aId av (by simp [hA0, av])
    have hBvE := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq bId bv (by simp [hB0, bv])
    have hCvE := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq cId cv (by simp [hC0, cv])
    have hANot : ∀ x ∈ av, ∀ w, evalSymS O mm env irE hist x ≠ .vF16 w := by
      intro x hx; rcases List.getElem_of_mem hx with ⟨k, hk, rfl⟩
      have hEqK := evalSymS_getD_map O mm env irE hist av k
      rw [hAvE, show av.getD k sUndef = av[k] by simp [List.getD, List.getElem?_eq_getElem hk]] at hEqK
      have hR := hRd' aId k; simp only [Option.map_map, Function.comp_def] at hR
      rw [hEqK] at hR; exact svalHasScalar_not_vF16 hR
    have hEvT32 := (evalSymV_zipWith3_f32 O hL mm env irE hist top av bv cv hANot).trans
      (zipWith3_congr _ hAvE hBvE hCvE)
    have hWfT32 := hZipWfT false av bv cv hAvW hBvW hCvW
    dsimp only [av, bv, cv] at hWfT32 hEvT32
    clear hAvW hBvW hCvW hAvE hBvE hCvE hANot hZipWfT
    rcases hOpT with rfl | rfl | rfl | rfl <;>
      (simp only [h16, Bool.false_eq_true, ↓reduceIte, hA0, hB0, hC0, Option.map_some] at hTyB hDomB ⊢
       exact hBind inst.result _ _ hWfT32 hEvT32 hTyB hDomB)

theorem symExecIrInst_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (m : IrModule) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (hTypeWf : checkIrTypeWf m = true)
    (hEnv : envWellTyped O m.toCfg env)
    (hInLen : ∀ iid info, m.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes)
    (prevBb instIdx : Nat) (symSt : SymIrState) (irSt : IrExecState)
    (hSim : irStateSim O mm env m irE sc0 symSt irSt)
    (hOk : (symExecIrInst mm m symSt instIdx).ok = true) :
    irStateSim O mm env m irE sc0 (symExecIrInst mm m symSt instIdx)
      (evalIrInst O mm m env prevBb irSt instIdx) := by
  have hSymOk : symSt.ok = true := by
    cases h : symSt.ok with
    | true => rfl
    | false => simp [symExecIrInst, h] at hOk
  have hTyPres := evalIrInst_preserves_typeWf O mm env m hTypeWf hEnv prevBb instIdx irSt
  have ⟨hRuLen, _, hDvWt, _, hCfLen, _, _, hTcLen, _, _, _, _, _, _, hSmpLen, _⟩ := hEnv
  rcases hSim with ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
  have ⟨hTy', hDom', hScF32'⟩ := hTyPres hTy hDom hScF32
  let hist := (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2
  let ver := symSt.scratchLog.length
  have hBind : ∀ (resId : Nat) (sv : SymV) (cv : VecVal),
      symVWf ver sv → evalSymV O mm env irE hist sv = cv →
      irEnvWellTyped m (setVal irSt.vals resId cv) →
      (∀ id, m.insts[id]? = none → setVal irSt.vals resId cv id = []) →
      irStateSim O mm env m irE sc0 { symSt with vals := symIrSet symSt.vals resId sv }
        { irSt with vals := setVal irSt.vals resId cv } := by
    intro resId sv cv hsvW hsvE hTyN hDomN
    refine ⟨hLogWf, ?_, ?_, hScEq, hScLen, hScF32, hTyN, hDomN, hOutWf, hOutEq, hDiscEq⟩
    · intro id v hl
      rcases symIrLookup_set_cases symSt.vals resId id sv v hl with ⟨_, rfl⟩ | ⟨_, hOld⟩
      · exact hsvW
      · exact hValsWf id v hOld
    · intro id v hl
      rcases symIrLookup_set_cases symSt.vals resId id sv v hl with ⟨rfl, rfl⟩ | ⟨hne, hOld⟩
      · simpa [setVal] using hsvE
      · simp [setVal, beq_false_of_ne hne, hValsEq id v hOld]
  unfold symExecIrInst at hOk ⊢
  unfold evalIrInst at hTy' hDom' hScF32' ⊢
  simp only [hSymOk, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
  cases hi : m.insts[instIdx]? with
  | none => exact ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
  | some inst =>
    simp only [hi] at hOk hTy' hDom' hScF32' ⊢
    cases hd : inst.dead with
    | true => exact ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
    | false =>
      simp only [hd, Bool.false_eq_true, ↓reduceIte] at hOk hTy' hDom' hScF32' ⊢
      have ⟨hResEq, hPayOk⟩ := checkIrTypeWf_at hTypeWf hi hd
      unfold evalIrInstNonPhi at hTy' hDom' hScF32' ⊢
      cases hp : inst.payload with
      | phi _ => simp [hp] at hOk
      | discard dOpt =>
        cases dOpt with
        | none =>
          simp only [hp] at hOk ⊢
          exact ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, rfl⟩
        | some _ => simp [hp] at hOk
      | constFloat b =>
        simp only [hp] at hOk hTy' hDom' ⊢
        by_cases h16 : (inst.ty.scalar == .float16) = true
        · simp only [h16, ↓reduceIte] at hOk hTy' hDom' ⊢
          exact hBind inst.result [sF16 (f32BitsToF16Bits b)] [.vF16 (f32BitsToF16Bits b)]
            (by intro s hs; simp at hs; subst hs; trivial) rfl hTy' hDom'
        · simp only [h16, Bool.false_eq_true, ↓reduceIte] at hOk hTy' hDom' ⊢
          exact hBind inst.result [sF32 b] [.vF32 b] (by intro s hs; simp at hs; subst hs; trivial) rfl hTy' hDom'
      | constFloat4 x y z w =>
        simp only [hp] at hOk hTy' hDom' ⊢
        by_cases h16 : (inst.ty.scalar == .float16) = true
        · simp only [h16, ↓reduceIte] at hOk hTy' hDom' ⊢
          exact hBind inst.result
            [sF16 (f32BitsToF16Bits x), sF16 (f32BitsToF16Bits y),
             sF16 (f32BitsToF16Bits z), sF16 (f32BitsToF16Bits w)]
            [.vF16 (f32BitsToF16Bits x), .vF16 (f32BitsToF16Bits y),
             .vF16 (f32BitsToF16Bits z), .vF16 (f32BitsToF16Bits w)]
            (by intro s hs; simp at hs; rcases hs with rfl | rfl | rfl | rfl <;> trivial) rfl hTy' hDom'
        · simp only [h16, Bool.false_eq_true, ↓reduceIte] at hOk hTy' hDom' ⊢
          exact hBind inst.result [sF32 x, sF32 y, sF32 z, sF32 w] [.vF32 x, .vF32 y, .vF32 z, .vF32 w]
            (by intro s hs; simp at hs; rcases hs with rfl | rfl | rfl | rfl <;> trivial) rfl hTy' hDom'
      | constInt w =>
        simp only [hp] at hOk hTy' hDom' ⊢
        exact hBind inst.result [sI32 w] [.vI32 w] (by intro s hs; simp at hs; subst hs; trivial) rfl hTy' hDom'
      | constUInt w =>
        simp only [hp] at hOk hTy' hDom' ⊢
        exact hBind inst.result [sI32 w] [.vI32 w] (by intro s hs; simp at hs; subst hs; trivial) rfl hTy' hDom'
      | constBool b =>
        simp only [hp] at hOk hTy' hDom' ⊢
        exact hBind inst.result [sBool b] [.vBool b] (by intro s hs; simp at hs; subst hs; trivial) rfl hTy' hDom'
      | loadInput iid =>
        simp only [hp] at hOk hTy' hDom' ⊢
        exact hBind inst.result (symLoadInput mm m.toCfg iid) (evalIrLoadInput O mm m.toCfg env iid)
          symVWf_symLoadInput (evalSymV_symLoadInput O mm env irE hist m.toCfg iid hEnv (hInLen iid)) hTy' hDom'
      | loadFunctionConstant fcId =>
        simp only [hp] at hOk hTy' hDom' ⊢
        exact hBind inst.result [.leaf (.funcConst fcId)] [.vI32 (env.funcConst fcId)]
          (by intro s hs; simp at hs; subst hs; trivial) rfl hTy' hDom'
      | loadRuntimeUniform src field idx =>
        simp only [hp] at hOk hTy' hDom' ⊢
        cases field <;>
          (dsimp only at hTy' hDom' ⊢;
           exact hBind inst.result _ _
             (symVWf_symLoadRuntimeUniform src _ idx)
             (evalSymV_symLoadRuntimeUniform O mm env irE hist m.toCfg src _ idx (hRuLen src _))
             hTy' hDom')
      | loadVertexStream stream offsetBytes d3dType _ _ =>
        simp only [hp] at hOk hTy' hDom' ⊢
        exact hBind inst.result (symVertexStreamDecode mm m.toCfg stream offsetBytes d3dType)
          (evalVertexStreamDecode O mm m.toCfg env stream offsetBytes d3dType)
          symVWf_symVertexStreamDecode
          (evalSymV_symVertexStreamDecode O mm env irE hist m.toCfg stream offsetBytes d3dType hDvWt) hTy' hDom'
      | loadConstInt idx =>
        simp only [hp] at hOk hTy' hDom' ⊢
        let baseF4 := if m.toCfg.useCompactInt then 0 else (if m.toCfg.isVs then 256 else 224)
        by_cases hLt : baseF4 + idx < 4294967296
        · dsimp only [baseF4] at hLt
          simp only [hLt, ↓reduceIte] at hOk ⊢
          apply hBind inst.result
            ((List.range 4).map fun lane => symBitcastToI32 (.constFloat (sI32 (UInt32.ofNat (baseF4 + idx))) lane))
            ((env.constFloat (baseF4 + idx)).map svalBitcastToI32) _ _ hTy' hDom'
          · intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; exact symSWf_symBitcastToI32 trivial
          · simp only [evalSymV, List.map_map, Function.comp_def, evalSymS_symBitcastToI32, evalSymS, evalSymLeaf]
            apply List.ext_getElem
            · simp [hCfLen (baseF4 + idx)]
            · intro i h1 h2
              have hi4 : i < (env.constFloat (baseF4 + idx)).length := by simpa using h2
              have hLt' : baseF4 + idx < 2 ^ 32 := by change baseF4 + idx < 4294967296; exact hLt
              simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem hi4, Option.getD_some,
                         UInt32.toNat_ofNat', Nat.mod_eq_of_lt hLt']
        · dsimp only [baseF4] at hLt; simp [hLt] at hOk
      | loadConstBool idx =>
        simp only [hp] at hOk hTy' hDom' ⊢
        let src := if m.toCfg.isVs then RuntimeUniformSource.drawVolatile else .fsVolatile
        let maskU := symBitcastToI32 (.leaf (.runtimeUniform src 0 3))
        apply hBind inst.result
          [symIcmp .ne (symIbin .and (symIbin .lshr maskU (sI32 (UInt32.ofNat (idx &&& 31)))) (sI32 1)) (sI32 0)]
          [.vBool (extractBoolFromMask (extractU32FromVec (env.runtimeUniform src 0) 3) idx)] _ _ hTy' hDom'
        · intro s hs; simp at hs; subst hs
          exact symSWf_symIcmp (symSWf_symIbin (symSWf_symIbin (symSWf_symBitcastToI32 (symSWf_leaf _)) (symSWf_leaf _)) (symSWf_leaf _)) (symSWf_leaf _)
        · simp only [evalSymV, List.map_cons, List.map_nil, evalSymS_symIcmp, evalSymS_symIbin,
                     evalSymS, evalSymLeaf, extractU32FromVec, extractBoolFromMask]
          rw [evalSymS_symBitcastToI32]
          have hW : ∃ w, svalBitcastToI32 ((env.runtimeUniform src 0).getD 3 .vUndef) = .vI32 w := by
            dsimp only [src]
            cases hVs : m.toCfg.isVs
            · simp only [Bool.false_eq_true, ↓reduceIte]; exact hEnv.2.2.2.1 3 (by decide)
            · simp only [↓reduceIte]; exact hDvWt 0 3 (by decide)
          rcases hW with ⟨w, hw⟩
          simp only [evalSymS, evalSymLeaf] at hw ⊢
          rw [hw]
          have hAnd31 : (UInt32.ofNat idx &&& 31) &&& 31 = UInt32.ofNat idx &&& 31 := by
            rw [UInt32.and_assoc, show (31 : UInt32) &&& 31 = 31 by decide]
          simp [evalSymBinary, evalIntBinOp, evalIcmp, hAnd31]
      | loadConstFloat idx relOpt =>
        simp only [hp, Option.map_map, Function.comp_def] at hOk hTy' hDom' ⊢
        cases relOpt with
        | none =>
          by_cases hrt : (!m.toCfg.hasRuntimeConstWrites) = true
          · simp only [hrt, ↓reduceIte] at hOk hTy' hDom' ⊢
            cases hdF : lookupDefFloat m.toCfg.defFloats idx with
            | some dv =>
              simp only [hdF] at hTy' hDom' ⊢
              apply hBind inst.result (dv.map fun s => match s with | .vF32 b => sF32 b | _ => sUndef) dv _ _ hTy' hDom'
              · intro s hs; simp at hs; rcases hs with ⟨t, _, rfl⟩; cases t <;> trivial
              · unfold lookupDefFloat at hdF
                cases hfn : m.toCfg.defFloats.find? (fun e => e.1 == idx) with
                | none => simp only [hfn] at hdF; cases hdF
                | some p =>
                  rcases p with ⟨_, x, y, z, w⟩
                  simp only [hfn, Option.some.injEq] at hdF; subst hdF; rfl
            | none =>
              simp only [hdF] at hOk hTy' hDom' ⊢
              let c := if m.toCfg.useDirectBanks then min idx m.toCfg.maxConstIdx else idx
              by_cases hLt : c < 4294967296
              · dsimp only [c] at hLt; simp only [hLt, ↓reduceIte] at hOk ⊢
                apply hBind inst.result ((List.range 4).map fun lane => .constFloat (sI32 (UInt32.ofNat c)) lane)
                  (env.constFloat c) _ _ hTy' hDom'
                · intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; trivial
                · simp only [evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf,
                             UInt32.toNat_ofNat']
                  have hMod : c % 4294967296 = c := Nat.mod_eq_of_lt hLt
                  rw [hMod]
                  apply List.ext_getElem
                  · simp [hCfLen c]
                  · intro i h1 h2
                    have hi : i < (env.constFloat c).length := by simpa using h2
                    simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem hi, Option.getD_some]
              · dsimp only [c] at hLt; simp [hLt] at hOk
          · simp only [hrt, Bool.false_eq_true, ↓reduceIte] at hOk hTy' hDom' ⊢
            by_cases hLt : idx < 4294967296
            · simp only [hLt, ↓reduceIte] at hOk ⊢
              apply hBind inst.result ((List.range 4).map fun lane => .constFloat (sI32 (UInt32.ofNat idx)) lane)
                (env.constFloat idx) _ _ hTy' hDom'
              · intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; trivial
              · simp only [evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf,
                           UInt32.toNat_ofNat', Nat.mod_eq_of_lt hLt]
                apply List.ext_getElem
                · simp [hCfLen idx]
                · intro i h1 h2
                  simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
            · simp [hLt] at hOk
        | some rId =>
          cases hR : symIrLookup symSt.vals rId with
          | none => simp [hR] at hOk
          | some rv =>
            simp only [hR] at hOk hTy' hDom' ⊢
            have hRvW := hValsWf rId rv hR
            have hRvE := hValsEq rId rv hR
            let effIdxS := symClampI32 mm (symIbin .add (sI32 (UInt32.ofNat idx)) (rv.getD 0 sUndef))
              (sI32 0) (sI32 (UInt32.ofNat m.toCfg.maxConstIdx))
            have hEffW : symSWf ver effIdxS :=
              symSWf_symClampI32 (symSWf_symIbin (symSWf_leaf _) (symSWf_getD hRvW 0)) (symSWf_leaf _) (symSWf_leaf _)
            let baseS := (List.range 4).map fun lane => SymS.constFloat effIdxS lane
            have hBaseW : symVWf ver baseS :=
              fun s hs => by simp [baseS] at hs; rcases hs with ⟨_, _, rfl⟩; exact hEffW
            have hOutW' : symVWf ver (if !m.toCfg.hasRuntimeConstWrites then symApplyDefOverlays mm m.toCfg.defFloats effIdxS baseS else baseS) := by
              split
              · exact symVWf_symApplyDefOverlays m.toCfg.defFloats hEffW hBaseW
              · exact hBaseW
            cases hG0 : (irSt.vals rId).getD 0 .vUndef with
            | vI32 rw =>
              simp only [hG0] at hTy' hDom' ⊢
              have hR0 : evalSymS O mm env irE hist (rv.getD 0 sUndef) = .vI32 rw := by
                rw [← evalSymS_getD_map, hRvE, hG0]
              have hEffE : evalSymS O mm env irE hist effIdxS =
                  .vI32 (clampI32Range (UInt32.ofNat idx + rw) 0 (UInt32.ofNat m.toCfg.maxConstIdx)) :=
                evalSymS_symClampI32 O mm env irE hist _ 0 _ _
                  (by simp only [evalSymS_symIbin, evalSymS, evalSymLeaf, hR0, evalSymBinary, evalIntBinOp])
              have hBaseE : evalSymV O mm env irE hist baseS =
                  env.constFloat (clampI32Range (UInt32.ofNat idx + rw) 0 (UInt32.ofNat m.toCfg.maxConstIdx)).toNat := by
                simp only [baseS, evalSymV, List.map_map, Function.comp_def, evalSymS, hEffE]
                apply List.ext_getElem
                · simp [hCfLen _]
                · intro i h1 h2
                  simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
              by_cases hrt : (!m.toCfg.hasRuntimeConstWrites) = true
              · simp only [hrt, ↓reduceIte] at hTy' hDom' hOutW' ⊢
                exact hBind inst.result _ _ hOutW'
                  (evalSymV_symApplyDefOverlays O mm env irE hist m.toCfg.defFloats effIdxS _ baseS _
                    hEffE hBaseE (hCfLen _)) hTy' hDom'
              · simp only [hrt, Bool.false_eq_true, ↓reduceIte] at hTy' hDom' hOutW' ⊢
                exact hBind inst.result _ _ hOutW' hBaseE hTy' hDom'
            | vBool _ | vF32 _ | vF16 _ | vUndef =>
              simp only [hG0] at hTy' hDom' ⊢
              have hR0 : ∀ w, evalSymS O mm env irE hist (rv.getD 0 sUndef) ≠ .vI32 w := by
                rw [← evalSymS_getD_map, hRvE, hG0]; intro w hc; cases hc
              have hEffN : ∀ w, evalSymS O mm env irE hist effIdxS ≠ .vI32 w :=
                evalSymS_symClampI32_nonI32 O mm env irE hist _ 0 _ (by
                  intro w hc
                  simp only [evalSymS_symIbin, evalSymS, evalSymLeaf, evalSymBinary] at hc
                  cases hv : evalSymS O mm env irE hist (rv.getD 0 sUndef) with
                  | vI32 u => exact hR0 u hv
                  | vBool _ | vF32 _ | vF16 _ | vUndef => rw [hv] at hc; cases hc)
              have hBaseE : evalSymV O mm env irE hist baseS = [.vUndef, .vUndef, .vUndef, .vUndef] := by
                simp only [baseS, show List.range 4 = [0, 1, 2, 3] by decide, evalSymV, List.map_cons, List.map_nil, evalSymS]
              by_cases hrt : (!m.toCfg.hasRuntimeConstWrites) = true
              · simp only [hrt, ↓reduceIte] at hTy' hDom' hOutW' ⊢
                exact hBind inst.result _ _ hOutW' (by
                  rw [evalSymV_symApplyDefOverlays_nonI32 O mm env irE hist m.toCfg.defFloats effIdxS hEffN baseS (by simp [baseS]) (by
                    intro c hc
                    simp only [baseS, List.getD, List.getElem?_map, List.getElem?_range hc, Option.map_some,
                               Option.getD_some, evalSymS])]
                  exact hBaseE) hTy' hDom'
              · simp only [hrt, Bool.false_eq_true, ↓reduceIte] at hTy' hDom' hOutW' ⊢
                exact hBind inst.result _ _ hOutW' hBaseE hTy' hDom'
      | loadScratch sid idxId =>
        simp only [hp] at hOk hTy' hDom' ⊢
        cases hI : symIrLookup symSt.vals idxId with
        | none => simp [hI] at hOk
        | some iv =>
          simp only [hI] at hOk hTy' hDom' ⊢
          have hIvW := hValsWf idxId iv hI
          have hIvE := hValsEq idxId iv hI
          let cIdxS := symClampI32 mm (iv.getD 0 sUndef) (sI32 0)
            (sI32 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1)))
          have hCIdxW : symSWf ver cIdxS := symSWf_symClampI32 (symSWf_getD hIvW 0) (symSWf_leaf _) (symSWf_leaf _)
          cases hG0 : (irSt.vals idxId).getD 0 .vUndef with
          | vI32 iw =>
            simp only [hG0] at hTy' hDom' ⊢
            apply hBind inst.result ((List.range 4).map fun c => .scratchLoad sid ver cIdxS c) _ _ _ hTy' hDom'
            · intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; exact ⟨Nat.le_refl ver, hCIdxW⟩
            · have hI0 : evalSymS O mm env irE hist (iv.getD 0 sUndef) = .vI32 iw := by
                rw [← evalSymS_getD_map, hIvE, hG0]
              have hCE := evalSymS_symClampI32 O mm env irE hist _ 0 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1)) iw hI0
              rw [show List.range 4 = [0, 1, 2, 3] by decide]
              simp only [cIdxS, evalSymV, List.map_cons, List.map_nil, evalSymS, hCE]
              dsimp only [hist, ver]; simp only [hScEq]
              exact vec4_eta (hScLen sid _)
          | vBool _ | vF32 _ | vF16 _ | vUndef =>
            simp only [hG0] at hTy' hDom' ⊢
            apply hBind inst.result ((List.range 4).map fun c => .scratchLoad sid ver cIdxS c) _ _ _ hTy' hDom'
            · intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; exact ⟨Nat.le_refl ver, hCIdxW⟩
            · have hI0 : ∀ w, evalSymS O mm env irE hist (iv.getD 0 sUndef) ≠ .vI32 w := by
                rw [← evalSymS_getD_map, hIvE, hG0]; intro w hc; cases hc
              have hCN := evalSymS_symClampI32_nonI32 O mm env irE hist _ 0 (UInt32.ofNat (m.toCfg.scratchCounts.getD sid 1 - 1)) hI0
              rw [show List.range 4 = [0, 1, 2, 3] by decide]
              simp only [evalSymV, List.map_cons, List.map_nil, evalSymS]
              cases hv : evalSymS O mm env irE hist cIdxS with
              | vI32 u => exact absurd hv (hCN u)
              | vBool _ | vF32 _ | vF16 _ | vUndef => rfl
      | unaryOp op src =>
        simp only [hp, Option.map_map, Function.comp_def] at hOk hTy' hDom' ⊢
        let srcTy := (m.insts[src]?.map (fun x : IrInst => x.ty.scalar)).getD .float32
        have hRaw := svalHasScalar_getD_raw m irSt.vals hTy hDom
        have hRd' := svalHasScalar_getD_rdF32 O m irSt.vals hTy hDom
        have hSymWfU : ∀ (xs : SymV) (is16 : Bool), symVWf ver xs →
            symVWf ver (xs.map fun s => symIrUnaryLane mm op srcTy s is16) := by
          intro xs is16 hxw s hs; simp at hs; rcases hs with ⟨t, ht, rfl⟩
          have htw := hxw t ht
          cases op <;> unfold symIrUnaryLane <;>
            first | exact htw | exact symSWf_mkRsq htw | exact symSWf_mkSqrt htw
                  | exact symSWf_mkExp2 htw | exact symSWf_mkFround htw
                  | exact symSWf_mkFpToSi (symSWf_mkFround htw) | (cases is16 <;> exact htw)
                  | (cases (srcTy == .uint32) <;> exact htw)
        cases hS : symIrLookup symSt.vals src with
        | none =>
          cases hc : (op == .castF16ToF32)
          · cases hc2 : (op == .castF32ToF16)
            · cases hw : (inst.ty.scalar == .float16) <;> simp [hc, hc2, hw, hS] at hOk
            · simp [hc, hc2, hS] at hOk
          · simp [hc, hS] at hOk
        | some s0 =>
          have hE16 : evalSymV O mm env irE hist (s0.map (SymS.un .fpExt)) = (irSt.vals src).map (toF32 O) := by
            rw [← hValsEq src s0 hS]; simp only [evalSymV, List.map_map, Function.comp_def]
            apply List.map_congr_left; intro u _; simp only [evalSymS]; cases evalSymS O mm env irE hist u <;> rfl
          have hT16 : evalSymV O mm env irE hist (s0.map (SymS.un .fpTrunc)) = (irSt.vals src).map (toF16 O) := by
            rw [← hValsEq src s0 hS]; simp only [evalSymV, List.map_map, Function.comp_def]
            apply List.map_congr_left; intro u _; simp only [evalSymS]; cases evalSymS O mm env irE hist u <;> rfl
          have hWExt : symVWf ver (s0.map (SymS.un .fpExt)) :=
            fun s hs => by simp at hs; rcases hs with ⟨u, hu, rfl⟩; exact hValsWf src s0 hS u hu
          have hWTr : symVWf ver (s0.map (SymS.un .fpTrunc)) :=
            fun s hs => by simp at hs; rcases hs with ⟨u, hu, rfl⟩; exact hValsWf src s0 hS u hu
          cases hc : (op == .castF16ToF32)
          · simp only [hc, Bool.false_eq_true, ↓reduceIte] at hOk hTy' hDom' ⊢
            cases hc2 : (op == .castF32ToF16)
            · simp only [hc2, Bool.false_eq_true, ↓reduceIte] at hOk hTy' hDom' ⊢
              by_cases h16 : (inst.ty.scalar == .float16) = true
              · simp only [h16, ↓reduceIte, hS] at hOk hTy' hDom' ⊢
                have hOp16 : (op = .neg ∨ op = .abs ∨ op = .saturate) ∧ irScalarOf m src = .float16 := by
                  simp only [hp, instPayloadTypeOk] at hPayOk
                  rw [eq_of_beq h16] at hPayOk
                  cases op <;> simp only [show (ScalarType.float16 == .float32) = false by decide,
                                          show (ScalarType.float16 == .int32) = false by decide,
                                          show (ScalarType.float16 == .uint32) = false by decide,
                                          show (ScalarType.float16 == .bool) = false by decide,
                                          beq_self_eq_true, Bool.true_and, Bool.false_or,
                                          beq_iff_eq] at hPayOk <;>
                    try cases hPayOk
                  · exact ⟨Or.inl rfl, hPayOk⟩
                  · exact ⟨Or.inr (Or.inl rfl), hPayOk⟩
                  · exact ⟨Or.inr (Or.inr rfl), hPayOk⟩
                  · cases hc2
                apply hBind inst.result _ _ (hSymWfU s0 true (hValsWf src s0 hS)) _ hTy' hDom'
                unfold evalSymV; rw [List.map_map]
                have hCongr : List.map (evalSymS O mm env irE hist ∘ fun s => symIrUnaryLane mm op srcTy s true) s0 =
                    List.map (evalIrUnaryLane O mm op srcTy ∘ evalSymS O mm env irE hist) s0 := by
                  apply List.map_congr_left; intro t ht
                  rcases List.getElem_of_mem ht with ⟨k, hk, rfl⟩
                  have hEqK := evalSymS_getD_map O mm env irE hist s0 k
                  rw [hValsEq src s0 hS, show s0.getD k sUndef = s0[k] by simp [List.getD, List.getElem?_eq_getElem hk]] at hEqK
                  have hFk : svalHasScalar .float16 (evalSymS O mm env irE hist s0[k]) := by
                    rw [← hEqK]; have h := hRaw src k; rw [hOp16.2] at h; exact h
                  exact evalSymS_symIrUnaryLane_f16 O mm env irE hist op hOp16.1 srcTy s0[k] hFk
                rw [hCongr, ← List.map_map]; exact congrArg (List.map (evalIrUnaryLane O mm op srcTy)) (hValsEq src s0 hS)
              · simp only [h16, Bool.false_eq_true, ↓reduceIte, hS, Option.map_some] at hOk hTy' hDom' ⊢
                let sv := match m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => s0.map (SymS.un .fpExt) | _ => s0
                have hSvW : symVWf ver sv := by
                  dsimp only [sv]; cases hT : m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with
                  | none => exact hValsWf src s0 hS
                  | some st => cases st <;> first | exact hWExt | exact hValsWf src s0 hS
                have hSvE : evalSymV O mm env irE hist sv =
                    match m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => (irSt.vals src).map (toF32 O) | _ => irSt.vals src := by
                  dsimp only [sv]; cases hT : m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with
                  | none => exact hValsEq src s0 hS
                  | some st => cases st <;> first | exact hE16 | exact hValsEq src s0 hS
                apply hBind inst.result _ _ (hSymWfU sv false hSvW) _ hTy' hDom'
                unfold evalSymV; rw [List.map_map]
                have hCongr : List.map (evalSymS O mm env irE hist ∘ fun s => symIrUnaryLane mm op srcTy s false) sv =
                    List.map (evalIrUnaryLane O mm op srcTy ∘ evalSymS O mm env irE hist) sv := by
                  apply List.map_congr_left; intro t ht
                  rcases List.getElem_of_mem ht with ⟨k, hk, rfl⟩
                  have hEqK := evalSymS_getD_map O mm env irE hist sv k
                  rw [hSvE, show sv.getD k sUndef = sv[k] by simp [List.getD, List.getElem?_eq_getElem hk]] at hEqK
                  have hNot := svalHasScalar_not_vF16 (by have := hRd' src k; simp only [Option.map_map, Function.comp_def] at this; rw [hEqK] at this; exact this)
                  exact evalSymS_symIrUnaryLane O hL mm env irE hist op srcTy sv[k] (fun _ => hNot)
                rw [hCongr, ← List.map_map]; exact congrArg (List.map (evalIrUnaryLane O mm op srcTy)) hSvE
            · have hOpEq : op = .castF32ToF16 := by cases op <;> first | rfl | (cases hc2)
              subst hOpEq
              simp only [hc2, ↓reduceIte, hS, Option.map_some] at hOk hTy' hDom' ⊢
              let sv := match m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => s0.map (SymS.un .fpExt) | _ => s0
              have hSvW : symVWf ver sv := by
                dsimp only [sv]; cases hT : m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with
                | none => exact hValsWf src s0 hS
                | some st => cases st <;> first | exact hWExt | exact hValsWf src s0 hS
              have hSvE : evalSymV O mm env irE hist sv =
                  match m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => (irSt.vals src).map (toF32 O) | _ => irSt.vals src := by
                dsimp only [sv]; cases hT : m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with
                | none => exact hValsEq src s0 hS
                | some st => cases st <;> first | exact hE16 | exact hValsEq src s0 hS
              apply hBind inst.result _ _ (hSymWfU sv _ hSvW) _ hTy' hDom'
              unfold evalSymV; rw [List.map_map]
              have hCongr : List.map (evalSymS O mm env irE hist ∘ fun s => symIrUnaryLane mm .castF32ToF16 srcTy s (inst.ty.scalar == .float16)) sv =
                  List.map (evalIrUnaryLane O mm .castF32ToF16 srcTy ∘ evalSymS O mm env irE hist) sv :=
                List.map_congr_left (fun t _ => by simp only [Function.comp_def, symIrUnaryLane, evalIrUnaryLane, evalSymS, evalSymUnary]; cases evalSymS O mm env irE hist t <;> rfl)
              rw [hCongr, ← List.map_map]; exact congrArg (List.map (evalIrUnaryLane O mm .castF32ToF16 srcTy)) hSvE
          · have hOpEq : op = .castF16ToF32 := by cases op <;> first | rfl | (cases hc)
            subst hOpEq
            simp only [hc, ↓reduceIte, hS, Option.map_some] at hOk hTy' hDom' ⊢
            let sv := match m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with | some .float32 => s0.map (SymS.un .fpTrunc) | _ => s0
            have hSvW : symVWf ver sv := by
              dsimp only [sv]; cases hT : m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with
              | none => exact hValsWf src s0 hS
              | some st => cases st <;> first | exact hWTr | exact hValsWf src s0 hS
            have hSvE : evalSymV O mm env irE hist sv =
                match m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with | some .float32 => (irSt.vals src).map (toF16 O) | _ => irSt.vals src := by
              dsimp only [sv]; cases hT : m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with
              | none => exact hValsEq src s0 hS
              | some st => cases st <;> first | exact hT16 | exact hValsEq src s0 hS
            apply hBind inst.result _ _ (hSymWfU sv _ hSvW) _ hTy' hDom'
            unfold evalSymV; rw [List.map_map]
            have hCongr : List.map (evalSymS O mm env irE hist ∘ fun s => symIrUnaryLane mm .castF16ToF32 srcTy s (inst.ty.scalar == .float16)) sv =
                List.map (evalIrUnaryLane O mm .castF16ToF32 srcTy ∘ evalSymS O mm env irE hist) sv :=
              List.map_congr_left (fun t _ => by simp only [Function.comp_def, symIrUnaryLane, evalIrUnaryLane, evalSymS, evalSymUnary]; cases evalSymS O mm env irE hist t <;> rfl)
            rw [hCongr, ← List.map_map]; exact congrArg (List.map (evalIrUnaryLane O mm .castF16ToF32 srcTy)) hSvE
      | binaryOp op lhs rhs =>
        simp only [hp, Option.map_map, Function.comp_def] at hOk hTy' hDom' ⊢
        have hRaw := svalHasScalar_getD_raw m irSt.vals hTy hDom
        let lhsTy := irScalarOf m lhs
        let rhsTy := irScalarOf m rhs
        let isCmp := op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le
        let cmpF16 := isCmp && (lhsTy == .float16) && (rhsTy == .float16)
        let useF16 := (inst.ty.scalar == .float16) || cmpF16
        have hLhsTy : ((m.insts[lhs]?.map (fun x : IrInst => x.ty.scalar)).getD .float32) = lhsTy := by
          simp only [lhsTy, irScalarOf, Option.map_map, Function.comp_def]
        have hZipWf : ∀ (bop : BinaryKind) (ty : ScalarType) (is16 : Bool) (xs ys : SymV),
            symVWf ver xs → symVWf ver ys → symVWf ver (List.zipWith (fun x y => symIrBinaryLane mm bop ty x y is16) xs ys) := by
          intro bop ty is16 xs ys hx hy s hs
          rcases mem_zipWith_of_mem hs with ⟨x, hxm, y, hym, rfl⟩
          have hxw := hx x hxm; have hyw := hy y hym
          cases bop <;> simp only [symIrBinaryLane] <;>
            repeat (first | exact ⟨hxw, hyw⟩ | exact trivial | exact symSWf_mkFmul hxw hyw
                          | (unfold mkFsub; split <;> first | exact hyw | exact ⟨hxw, hyw⟩)
                          | (unfold mkFsub16; split <;> first | exact hyw | exact ⟨hxw, hyw⟩)
                          | split)
        have hRd' := svalHasScalar_getD_rdF32 O m irSt.vals hTy hDom
        cases hA0 : symIrLookup symSt.vals lhs with
        | none =>
          cases h16 : (inst.ty.scalar == .float16) <;> cases op <;> simp [h16, hA0] at hOk
        | some a0 =>
          cases hB0 : symIrLookup symSt.vals rhs with
          | none =>
            cases h16 : (inst.ty.scalar == .float16) <;> cases op <;> simp [h16, hA0, hB0] at hOk
          | some b0 =>
            let av := match m.insts[lhs]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => a0.map (SymS.un .fpExt) | _ => a0
            let bv := match m.insts[rhs]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => b0.map (SymS.un .fpExt) | _ => b0
            have hAvW := symVWf_rdF32 m symSt.vals hValsWf lhs av (by simp [hA0, av])
            have hBvW := symVWf_rdF32 m symSt.vals hValsWf rhs bv (by simp [hB0, bv])
            have hAOk := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq lhs av (by simp [hA0, av])
            have hBOk := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq rhs bv (by simp [hB0, bv])
            have hElem : ∀ (id : Nat) (xs : SymV),
                evalSymV O mm env irE hist xs =
                  (match m.insts[id]?.map (fun z : IrInst => z.ty.scalar) with
                   | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id) →
                ∀ x ∈ xs, svalHasScalar (postF32 (irScalarOf m id)) (evalSymS O mm env irE hist x) := by
              intro id xs hEv x hx
              rcases List.getElem_of_mem hx with ⟨k, hk, rfl⟩
              have hEqK := evalSymS_getD_map O mm env irE hist xs k
              rw [hEv, show xs.getD k sUndef = xs[k] by simp [List.getD, List.getElem?_eq_getElem hk]] at hEqK
              rw [← hEqK]
              have hR := hRd' id k; simp only [Option.map_map, Function.comp_def] at hR
              cases hT : m.insts[id]?.map (fun z : IrInst => z.ty.scalar) with
              | none => simpa [hT] using hR
              | some s => cases s <;> simpa [hT] using hR
            have hElemRaw : ∀ (id : Nat) (xs : SymV),
                evalSymV O mm env irE hist xs = irSt.vals id →
                ∀ x ∈ xs, svalHasScalar (irScalarOf m id) (evalSymS O mm env irE hist x) := by
              intro id xs hEv x hx
              rcases List.getElem_of_mem hx with ⟨k, hk, rfl⟩
              have hEqK := evalSymS_getD_map O mm env irE hist xs k
              rw [hEv, show xs.getD k sUndef = xs[k] by simp [List.getD, List.getElem?_eq_getElem hk]] at hEqK
              rw [← hEqK]; exact hRaw id k
            have hA0W := hValsWf lhs a0 hA0
            have hB0W := hValsWf rhs b0 hB0
            have hA0E := hValsEq lhs a0 hA0
            have hB0E := hValsEq rhs b0 hB0
            if hDp2 : op = .dp2 then
              subst hDp2
              by_cases h16 : (inst.ty.scalar == .float16) = true
              · simp only [h16, ↓reduceIte, hA0, hB0, Option.map_some] at hOk hTy' hDom' ⊢
                apply hBind inst.result _ _ _ _ hTy' hDom'
                · intro s hs; simp at hs; subst hs
                  exact ⟨symSWf_getD hA0W 0, symSWf_getD hA0W 1, symSWf_getD hB0W 0, symSWf_getD hB0W 1⟩
                · simp only [evalSymV, List.map_cons, List.map_nil, evalSymS]
                  repeat rw [← evalSymS_getD_map]
                  exact evalFdot2S_congr O hA0E hB0E
              · simp only [h16, Bool.false_eq_true, ↓reduceIte, hA0, hB0, Option.map_some] at hOk hTy' hDom' ⊢
                apply hBind inst.result _ _ _ _ hTy' hDom'
                · intro s hs; simp at hs; subst hs
                  exact ⟨symSWf_getD hAvW 0, symSWf_getD hAvW 1, symSWf_getD hBvW 0, symSWf_getD hBvW 1⟩
                · simp only [evalSymV, List.map_cons, List.map_nil, evalSymS]
                  repeat rw [← evalSymS_getD_map]
                  exact evalFdot2S_congr O hAOk hBOk
            else if hDp3 : op = .dp3 then
              subst hDp3
              by_cases h16 : (inst.ty.scalar == .float16) = true
              · simp only [h16, ↓reduceIte, hA0, hB0, Option.map_some] at hOk hTy' hDom' ⊢
                apply hBind inst.result _ _ _ _ hTy' hDom'
                · intro s hs; simp at hs; subst hs
                  exact ⟨symSWf_getD hA0W 0, symSWf_getD hA0W 1, symSWf_getD hA0W 2,
                         symSWf_getD hB0W 0, symSWf_getD hB0W 1, symSWf_getD hB0W 2⟩
                · simp only [evalSymV, List.map_cons, List.map_nil, evalSymS]
                  repeat rw [← evalSymS_getD_map]
                  exact evalFdot3S_congr O hA0E hB0E
              · simp only [h16, Bool.false_eq_true, ↓reduceIte, hA0, hB0, Option.map_some] at hOk hTy' hDom' ⊢
                apply hBind inst.result _ _ _ _ hTy' hDom'
                · intro s hs; simp at hs; subst hs
                  exact ⟨symSWf_getD hAvW 0, symSWf_getD hAvW 1, symSWf_getD hAvW 2,
                         symSWf_getD hBvW 0, symSWf_getD hBvW 1, symSWf_getD hBvW 2⟩
                · simp only [evalSymV, List.map_cons, List.map_nil, evalSymS]
                  repeat rw [← evalSymS_getD_map]
                  exact evalFdot3S_congr O hAOk hBOk
            else if hDp4 : op = .dp4 then
              subst hDp4
              by_cases h16 : (inst.ty.scalar == .float16) = true
              · simp only [h16, ↓reduceIte, hA0, hB0, Option.map_some] at hOk hTy' hDom' ⊢
                apply hBind inst.result _ _ _ _ hTy' hDom'
                · intro s hs; simp at hs; subst hs
                  exact ⟨symSWf_getD hA0W 0, symSWf_getD hA0W 1, symSWf_getD hA0W 2, symSWf_getD hA0W 3,
                         symSWf_getD hB0W 0, symSWf_getD hB0W 1, symSWf_getD hB0W 2, symSWf_getD hB0W 3⟩
                · simp only [evalSymV, List.map_cons, List.map_nil, evalSymS]
                  repeat rw [← evalSymS_getD_map]
                  exact evalFdot4S_congr O hA0E hB0E
              · simp only [h16, Bool.false_eq_true, ↓reduceIte, hA0, hB0, Option.map_some] at hOk hTy' hDom' ⊢
                apply hBind inst.result _ _ _ _ hTy' hDom'
                · intro s hs; simp at hs; subst hs
                  exact ⟨symSWf_getD hAvW 0, symSWf_getD hAvW 1, symSWf_getD hAvW 2, symSWf_getD hAvW 3,
                         symSWf_getD hBvW 0, symSWf_getD hBvW 1, symSWf_getD hBvW 2, symSWf_getD hBvW 3⟩
                · simp only [evalSymV, List.map_cons, List.map_nil, evalSymS]
                  repeat rw [← evalSymS_getD_map]
                  exact evalFdot4S_congr O hAOk hBOk
            else if hCrs : op = .crs then
              subst hCrs
              by_cases h16 : (inst.ty.scalar == .float16) = true
              · simp only [h16, ↓reduceIte, hA0, hB0, Option.map_some] at hOk hTy' hDom' ⊢
                apply hBind inst.result _ _ _ _ hTy' hDom'
                · intro s hs; simp at hs; rcases hs with rfl | rfl | rfl | rfl <;>
                    first | trivial | exact ⟨⟨symSWf_getD hA0W _, symSWf_getD hB0W _⟩, ⟨symSWf_getD hA0W _, symSWf_getD hB0W _⟩⟩
                · simp only [evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf]
                  repeat rw [← evalSymS_getD_map]
                  exact evalCrs16_congr O mm hA0E hB0E
              · simp only [h16, Bool.false_eq_true, ↓reduceIte, hA0, hB0, Option.map_some] at hOk hTy' hDom' ⊢
                apply hBind inst.result _ _ _ _ hTy' hDom'
                · intro s hs; simp at hs; rcases hs with rfl | rfl | rfl | rfl <;>
                    first | trivial | exact ⟨⟨symSWf_getD hAvW _, symSWf_getD hBvW _⟩, ⟨symSWf_getD hAvW _, symSWf_getD hBvW _⟩⟩
                · simp only [evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf]
                  repeat rw [← evalSymS_getD_map]
                  exact evalCrs_congr O mm hAOk hBOk
            else
              have hNotSpec : op ≠ .dp2 ∧ op ≠ .dp3 ∧ op ≠ .dp4 ∧ op ≠ .crs := ⟨hDp2, hDp3, hDp4, hCrs⟩
              have hR := symExecIrInst_sound_binaryZip O hL mm env m irE sc0 hTypeWf hEnv prevBb instIdx symSt irSt
                inst op lhs rhs a0 b0 ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
                hi hd hSymOk hp hNotSpec hA0 hB0
              unfold symExecIrInst evalIrInst evalIrInstNonPhi at hR
              simpa only [hi, hd, hSymOk, Bool.not_true, Bool.false_eq_true, ↓reduceIte, hp, Option.map_map, Function.comp_def, hA0, hB0] using hR
      | ternaryOp op aId bId cId =>
        simp only [hp, Option.map_map, Function.comp_def] at hOk hTy' hDom' ⊢
        if hDp2A : op = .dp2Add then
          subst hDp2A
          cases hA0 : symIrLookup symSt.vals aId with
          | none => cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hA0] at hOk
          | some a0 =>
            cases hB0 : symIrLookup symSt.vals bId with
            | none => cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hA0, hB0] at hOk
            | some b0 =>
              cases hC0 : symIrLookup symSt.vals cId with
              | none => cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hA0, hB0, hC0] at hOk
              | some c0 =>
                by_cases h16 : (inst.ty.scalar == .float16) = true
                · simp only [h16, ↓reduceIte, hA0, hB0, hC0] at hOk hTy' hDom' ⊢
                  apply hBind inst.result _ _ _ _ hTy' hDom'
                  · intro s hs; simp at hs; subst hs
                    exact ⟨⟨symSWf_getD (hValsWf aId a0 hA0) 0, symSWf_getD (hValsWf aId a0 hA0) 1,
                            symSWf_getD (hValsWf bId b0 hB0) 0, symSWf_getD (hValsWf bId b0 hB0) 1⟩,
                           symSWf_getD (hValsWf cId c0 hC0) 0⟩
                  · simp only [evalSymV, List.map_cons, List.map_nil, evalSymS]
                    repeat rw [← evalSymS_getD_map]
                    exact evalDp2Add16_congr O mm (hValsEq aId a0 hA0) (hValsEq bId b0 hB0) (hValsEq cId c0 hC0)
                · simp only [h16, Bool.false_eq_true, ↓reduceIte, hA0, hB0, hC0, Option.map_some] at hOk hTy' hDom' ⊢
                  let av := match m.insts[aId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => a0.map (SymS.un .fpExt) | _ => a0
                  let bv := match m.insts[bId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => b0.map (SymS.un .fpExt) | _ => b0
                  let cv := match m.insts[cId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => c0.map (SymS.un .fpExt) | _ => c0
                  have hAvW := symVWf_rdF32 m symSt.vals hValsWf aId av (by simp [hA0, av])
                  have hBvW := symVWf_rdF32 m symSt.vals hValsWf bId bv (by simp [hB0, bv])
                  have hCvW := symVWf_rdF32 m symSt.vals hValsWf cId cv (by simp [hC0, cv])
                  have hAvE := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq aId av (by simp [hA0, av])
                  have hBvE := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq bId bv (by simp [hB0, bv])
                  have hCvE := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq cId cv (by simp [hC0, cv])
                  apply hBind inst.result _ _ _ _ hTy' hDom'
                  · intro s hs; simp at hs; subst hs
                    exact ⟨⟨symSWf_getD hAvW 0, symSWf_getD hAvW 1, symSWf_getD hBvW 0, symSWf_getD hBvW 1⟩, symSWf_getD hCvW 0⟩
                  · simp only [evalSymV, List.map_cons, List.map_nil, evalSymS]
                    repeat rw [← evalSymS_getD_map]
                    exact evalDp2Add_congr O mm hAvE hBvE hCvE
        else if hSelOp : op = .select then
          subst hSelOp
          cases hA : symIrLookup symSt.vals aId with
          | none => simp [hA] at hOk
          | some cond =>
            cases hB0 : symIrLookup symSt.vals bId with
            | none => cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hA, hB0] at hOk
            | some b0 =>
              cases hC0 : symIrLookup symSt.vals cId with
              | none => cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hA, hB0, hC0] at hOk
              | some c0 =>
                have hCW := hValsWf aId cond hA; have hCE := hValsEq aId cond hA
                change evalSymV O mm env irE hist cond = irSt.vals aId at hCE
                have hSel : ∀ (tv fv : SymV) (tV fV : VecVal),
                    symVWf ver tv → evalSymV O mm env irE hist tv = tV →
                    symVWf ver fv → evalSymV O mm env irE hist fv = fV →
                    (if cond.length == 1 then
                      if tv.length == fv.length then
                        ({ vals := symIrSet symSt.vals inst.result
                            ((List.range tv.length).map fun c =>
                              symSelectVal mm (cond.getD 0 sUndef) (tv.getD c sUndef) (fv.getD c sUndef))
                           scratchLog := symSt.scratchLog, outputs := symSt.outputs, discarded := symSt.discarded, ok := true } : SymIrState)
                      else ({ symSt with ok := false } : SymIrState)
                     else
                      ({ vals := symIrSet symSt.vals inst.result (symZipWith3 (symSelectVal mm) cond tv fv)
                         scratchLog := symSt.scratchLog, outputs := symSt.outputs, discarded := symSt.discarded, ok := true } : SymIrState)).ok = true →
                    irEnvWellTyped m
                      ((match (if (irSt.vals aId).length == 1 then
                           some (match (irSt.vals aId).getD 0 .vUndef with
                             | .vBool true => tV | .vBool false => fV | _ => List.replicate tV.length .vUndef)
                          else some (zipWith3 (evalIrTernaryLane O mm .select) (irSt.vals aId) tV fV)) with
                        | some v => ({ vals := setVal irSt.vals inst.result v, scratches := irSt.scratches, outputs := irSt.outputs, discarded := irSt.discarded } : IrExecState)
                        | none => irSt).vals) →
                    (∀ id, m.insts[id]? = none →
                      ((match (if (irSt.vals aId).length == 1 then
                           some (match (irSt.vals aId).getD 0 .vUndef with
                             | .vBool true => tV | .vBool false => fV | _ => List.replicate tV.length .vUndef)
                          else some (zipWith3 (evalIrTernaryLane O mm .select) (irSt.vals aId) tV fV)) with
                        | some v => ({ vals := setVal irSt.vals inst.result v, scratches := irSt.scratches, outputs := irSt.outputs, discarded := irSt.discarded } : IrExecState)
                        | none => irSt).vals) id = []) →
                    irStateSim O mm env m irE sc0
                      (if cond.length == 1 then
                        if tv.length == fv.length then
                          ({ vals := symIrSet symSt.vals inst.result
                              ((List.range tv.length).map fun c =>
                                symSelectVal mm (cond.getD 0 sUndef) (tv.getD c sUndef) (fv.getD c sUndef))
                             scratchLog := symSt.scratchLog, outputs := symSt.outputs, discarded := symSt.discarded, ok := true } : SymIrState)
                        else ({ symSt with ok := false } : SymIrState)
                       else
                        ({ vals := symIrSet symSt.vals inst.result (symZipWith3 (symSelectVal mm) cond tv fv)
                           scratchLog := symSt.scratchLog, outputs := symSt.outputs, discarded := symSt.discarded, ok := true } : SymIrState))
                      (match (if (irSt.vals aId).length == 1 then
                          some (match (irSt.vals aId).getD 0 .vUndef with
                            | .vBool true => tV | .vBool false => fV | _ => List.replicate tV.length .vUndef)
                         else some (zipWith3 (evalIrTernaryLane O mm .select) (irSt.vals aId) tV fV)) with
                       | some v => ({ vals := setVal irSt.vals inst.result v, scratches := irSt.scratches, outputs := irSt.outputs, discarded := irSt.discarded } : IrExecState)
                       | none => irSt) := by
                  intro tv fv tV fV hTW hTE hFW hFE hOkS hTyS hDomS
                  by_cases h1 : (cond.length == 1) = true
                  · have hCLen : ((irSt.vals aId).length == 1) = true := by rw [← hCE, evalSymV_length]; exact h1
                    simp only [h1, ↓reduceIte] at hOkS ⊢
                    simp only [hCLen, ↓reduceIte] at hTyS hDomS ⊢
                    by_cases hEqL : (tv.length == fv.length) = true
                    · have hTFLen : tv.length = fv.length := eq_of_beq hEqL
                      simp only [hEqL, ↓reduceIte]
                      exact hBind inst.result _ _
                        (fun s hs => by simp at hs; rcases hs with ⟨c, _, rfl⟩; exact symSWf_symSelectVal (symSWf_getD hCW 0) (symSWf_getD hTW c) (symSWf_getD hFW c))
                        (by unfold evalSymV
                            simp only [List.map_map, Function.comp_def, evalSymS_symSelectVal, ← evalSymS_getD_map, hCE]
                            cases (irSt.vals aId).getD 0 .vUndef with
                            | vBool b =>
                              cases b
                              · rw [← hFE]; simp only [evalSymTernary]
                                apply List.ext_getElem
                                · simp [evalSymV_length, hTFLen]
                                · intro i _ h2i
                                  simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2i, Option.getD_some]
                              · rw [← hTE]; simp only [evalSymTernary]
                                apply List.ext_getElem
                                · simp [evalSymV_length]
                                · intro i _ h2i
                                  simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2i, Option.getD_some]
                            | _ =>
                              rw [← hTE]; simp only [evalSymTernary]
                              apply List.ext_getElem <;> simp [evalSymV_length])
                        hTyS hDomS
                    · simp [hEqL] at hOkS
                  · have hCLen : ((irSt.vals aId).length == 1) = false := by rw [← hCE, evalSymV_length]; exact Bool.eq_false_iff.mpr h1
                    simp only [h1, Bool.false_eq_true, ↓reduceIte]
                    simp only [hCLen, Bool.false_eq_true, ↓reduceIte] at hTyS hDomS ⊢
                    exact hBind inst.result _ _
                      (symVWf_symZipWith3 (symSelectVal mm) (fun _ _ _ => symSWf_symSelectVal) cond tv fv hCW hTW hFW)
                      (by rw [evalSymS_zipWith_3 O mm env irE hist (symSelectVal mm) (evalIrTernaryLane O mm .select)
                                (fun x y z => by rw [evalSymS_symSelectVal]; cases evalSymS O mm env irE hist x with | vBool b => cases b <;> rfl | _ => rfl),
                              hCE, hTE, hFE])
                      hTyS hDomS
                by_cases h16 : (inst.ty.scalar == .float16) = true
                · simp only [h16, ↓reduceIte, hA, hB0, hC0] at hOk hTy' hDom' ⊢
                  exact hSel b0 c0 (irSt.vals bId) (irSt.vals cId) (hValsWf bId b0 hB0) (hValsEq bId b0 hB0) (hValsWf cId c0 hC0) (hValsEq cId c0 hC0) hOk hTy' hDom'
                · simp only [h16, Bool.false_eq_true, ↓reduceIte, hA, hB0, hC0, Option.map_some] at hOk hTy' hDom' ⊢
                  let bv := match m.insts[bId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => b0.map (SymS.un .fpExt) | _ => b0
                  let cv := match m.insts[cId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => c0.map (SymS.un .fpExt) | _ => c0
                  let cbv := match m.insts[bId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => (irSt.vals bId).map (toF32 O) | _ => irSt.vals bId
                  let ccv := match m.insts[cId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => (irSt.vals cId).map (toF32 O) | _ => irSt.vals cId
                  exact hSel bv cv cbv ccv (symVWf_rdF32 m symSt.vals hValsWf bId bv (by simp [hB0, bv])) (evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq bId bv (by simp [hB0, bv]))
                    (symVWf_rdF32 m symSt.vals hValsWf cId cv (by simp [hC0, cv])) (evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq cId cv (by simp [hC0, cv])) hOk hTy' hDom'
        else
          have hOpT : op = .mad ∨ op = .lrp ∨ op = .cmp ∨ op = .cnd := by
            cases op <;> first | exact (hDp2A rfl).elim | exact (hSelOp rfl).elim | simp
          cases hA0 : symIrLookup symSt.vals aId with
          | none =>
            rcases hOpT with rfl | rfl | rfl | rfl <;>
              (cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hA0] at hOk)
          | some a0 =>
            cases hB0 : symIrLookup symSt.vals bId with
            | none =>
              rcases hOpT with rfl | rfl | rfl | rfl <;>
                (cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hA0, hB0] at hOk)
            | some b0 =>
              cases hC0 : symIrLookup symSt.vals cId with
              | none =>
                rcases hOpT with rfl | rfl | rfl | rfl <;>
                  (cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hA0, hB0, hC0] at hOk)
              | some c0 =>
                have hR := symExecIrInst_sound_ternaryAlu O hL mm env m irE sc0 hTypeWf hEnv prevBb instIdx symSt irSt
                  inst op aId bId cId a0 b0 c0 ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
                  hi hd hSymOk hp hOpT hA0 hB0 hC0
                unfold symExecIrInst evalIrInst evalIrInstNonPhi at hR
                simpa only [hi, hd, hSymOk, Bool.not_true, Bool.false_eq_true, ↓reduceIte, hp, Option.map_map, Function.comp_def, hA0, hB0, hC0] using hR
      | swizzle src l0 l1 l2 l3 outLanes =>
        simp only [hp, Option.map_map, Function.comp_def] at hOk hTy' hDom' ⊢
        cases hS0 : symIrLookup symSt.vals src with
        | none => cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hS0] at hOk
        | some s0 =>
          have hSwz : ∀ (xs : SymV) (cxs : VecVal), symVWf ver xs → evalSymV O mm env irE hist xs = cxs →
              irEnvWellTyped m (match (if cxs.length == 1 then some (List.replicate outLanes (cxs.getD 0 .vUndef)) else some (([l0, l1, l2, l3].take outLanes).map fun l => cxs.getD l .vUndef)) with
                | some outV => ({ irSt with vals := setVal irSt.vals inst.result outV } : IrExecState) | none => irSt).vals →
              (∀ id, m.insts[id]? = none → (match (if cxs.length == 1 then some (List.replicate outLanes (cxs.getD 0 .vUndef)) else some (([l0, l1, l2, l3].take outLanes).map fun l => cxs.getD l .vUndef)) with
                | some outV => ({ irSt with vals := setVal irSt.vals inst.result outV } : IrExecState) | none => irSt).vals id = []) →
              irStateSim O mm env m irE sc0
                (if xs.length == 1 then { symSt with vals := symIrSet symSt.vals inst.result (List.replicate outLanes (xs.getD 0 sUndef)), ok := true }
                 else { symSt with vals := symIrSet symSt.vals inst.result (([l0, l1, l2, l3].take outLanes).map fun l => xs.getD l sUndef), ok := true })
                (match (if cxs.length == 1 then some (List.replicate outLanes (cxs.getD 0 .vUndef)) else some (([l0, l1, l2, l3].take outLanes).map fun l => cxs.getD l .vUndef)) with
                  | some outV => ({ irSt with vals := setVal irSt.vals inst.result outV } : IrExecState) | none => irSt) := by
            intro xs cxs hW hE hTyS hDomS
            by_cases h1 : (xs.length == 1) = true
            · have hL1 : (cxs.length == 1) = true := by rw [← hE, evalSymV_length]; exact h1
              simp only [h1, hL1, ↓reduceIte] at hTyS hDomS ⊢
              rw [symIrState_ok_true_eq symSt hSymOk]
              exact hBind inst.result _ _
                (fun s hs => by simp only [List.mem_replicate] at hs; rcases hs with ⟨_, rfl⟩; exact symSWf_getD hW 0)
                (by unfold evalSymV; simp only [List.map_replicate, ← evalSymS_getD_map, hE]) hTyS hDomS
            · have hL1 : (cxs.length == 1) = false := by rw [← hE, evalSymV_length]; exact Bool.eq_false_iff.mpr h1
              simp only [h1, hL1, Bool.false_eq_true, ↓reduceIte] at hTyS hDomS ⊢
              rw [symIrState_ok_true_eq symSt hSymOk]
              exact hBind inst.result _ _
                (fun s hs => by simp only [List.mem_map] at hs; rcases hs with ⟨l, _, rfl⟩; exact symSWf_getD hW l)
                (by unfold evalSymV; simp only [List.map_map, Function.comp_def, ← evalSymS_getD_map, hE]) hTyS hDomS
          by_cases h16 : (inst.ty.scalar == .float16) = true
          · simp only [h16, ↓reduceIte, hS0] at hOk hTy' hDom' ⊢
            exact hSwz s0 (irSt.vals src) (hValsWf src s0 hS0) (hValsEq src s0 hS0) hTy' hDom'
          · simp only [h16, Bool.false_eq_true, ↓reduceIte, hS0, Option.map_some] at hOk hTy' hDom' ⊢
            let sv := match m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => s0.map (SymS.un .fpExt) | _ => s0
            let cv := match m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => (irSt.vals src).map (toF32 O) | _ => irSt.vals src
            have hSvW : symVWf ver sv := symVWf_rdF32 m symSt.vals hValsWf src sv (by simp [hS0, sv])
            have hSvE : evalSymV O mm env irE hist sv = cv := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq src sv (by simp [hS0, sv])
            exact hSwz sv cv hSvW hSvE hTy' hDom'
      | extractLane src lane =>
        simp only [hp, Option.map_map, Function.comp_def] at hOk hTy' hDom' ⊢
        cases hS0 : symIrLookup symSt.vals src with
        | none => cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hS0] at hOk
        | some s0 =>
          by_cases h16 : (inst.ty.scalar == .float16) = true
          · simp only [h16, ↓reduceIte, hS0] at hOk hTy' hDom' ⊢
            exact hBind inst.result [s0.getD lane sUndef] [(irSt.vals src).getD lane .vUndef]
              (fun s hs => by simp only [List.mem_singleton] at hs; subst hs; exact symSWf_getD (hValsWf src s0 hS0) lane)
              (by unfold evalSymV; simp only [List.map_cons, List.map_nil]; rw [← evalSymS_getD_map, hValsEq src s0 hS0]) hTy' hDom'
          · simp only [h16, Bool.false_eq_true, ↓reduceIte, hS0, Option.map_some] at hOk hTy' hDom' ⊢
            let sv := match m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => s0.map (SymS.un .fpExt) | _ => s0
            have hSvE := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq src sv (by simp [hS0, sv])
            dsimp only [sv] at hSvE
            exact hBind inst.result [sv.getD lane sUndef] _
              (fun s hs => by simp only [List.mem_singleton] at hs; subst hs; exact symSWf_getD (symVWf_rdF32 m symSt.vals hValsWf src sv (by simp [hS0, sv])) lane)
              (by unfold evalSymV; simp only [List.map_cons, List.map_nil]
                  rw [← evalSymS_getD_map]
                  cases hT : m.insts[src]?.map (fun x : IrInst => x.ty.scalar) with
                  | none => simp only [hT, sv] at hSvE ⊢; rw [hSvE]
                  | some sc => cases sc <;> (simp only [hT, sv] at hSvE ⊢; rw [hSvE]))
              hTy' hDom'
      | constructVec e0 e1 e2 e3 count =>
        simp only [hp, Option.map_map, Function.comp_def] at hOk hTy' hDom' ⊢
        by_cases h16 : (inst.ty.scalar == .float16) = true
        · simp only [h16, ↓reduceIte] at hOk hTy' hDom' ⊢
          split at hOk
          · rename_i hAll
            have hIn : ∀ id ∈ [e0, e1, e2, e3].take count, ∃ v0, symIrLookup symSt.vals id = some v0 := by
              intro id hid
              have hSome := List.all_eq_true.mp hAll _ (List.mem_map_of_mem hid)
              cases hL : symIrLookup symSt.vals id with | none => simp [hL] at hSome | some v0 => exact ⟨v0, rfl⟩
            simp only [hAll, ↓reduceIte] at ⊢
            apply hBind inst.result _ _ _ _ hTy' hDom'
            · intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨ov, ⟨id, hid, rfl⟩, rfl⟩
              rcases hIn id hid with ⟨v0, hL⟩; simp only [hL, Option.getD_some]; exact symSWf_getD (hValsWf id v0 hL) 0
            · simp only [evalSymV, List.map_map, Function.comp_def]
              apply List.map_congr_left; intro id hid
              rcases hIn id hid with ⟨v0, hL⟩
              rw [hL]; simp only [Option.getD_some]
              rw [← evalSymS_getD_map, hValsEq id v0 hL]
          · cases hOk
        · simp only [h16, Bool.false_eq_true, ↓reduceIte] at hOk hTy' hDom' ⊢
          split at hOk
          · rename_i hAll
            have hIn : ∀ id ∈ [e0, e1, e2, e3].take count, ∃ v0, symIrLookup symSt.vals id = some v0 := by
              intro id hid
              have hSome := List.all_eq_true.mp hAll _ (List.mem_map_of_mem hid)
              cases hL : symIrLookup symSt.vals id with | none => simp [hL] at hSome | some v0 => exact ⟨v0, rfl⟩
            simp only [hAll, ↓reduceIte] at ⊢
            apply hBind inst.result _ _ _ _ hTy' hDom'
            · intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨ov, ⟨id, hid, rfl⟩, rfl⟩
              rcases hIn id hid with ⟨v0, hL⟩
              let sv := match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => v0.map (SymS.un .fpExt) | _ => v0
              simp only [hL, Option.map_some, Option.getD_some]
              exact symSWf_getD (symVWf_rdF32 m symSt.vals hValsWf id sv (by simp [hL, sv])) 0
            · simp only [evalSymV, List.map_map, Function.comp_def]
              apply List.map_congr_left; intro id hid
              rcases hIn id hid with ⟨v0, hL⟩
              let sv := match m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => v0.map (SymS.un .fpExt) | _ => v0
              rw [hL]; simp only [Option.map_some, Option.getD_some]
              have hSvE := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq id sv (by simp [hL, sv])
              dsimp only [sv] at hSvE
              rw [← evalSymS_getD_map]
              cases hT : m.insts[id]?.map (fun x : IrInst => x.ty.scalar) with
              | none => simp only [hT] at hSvE ⊢; rw [hSvE]
              | some sc => cases sc <;> (simp only [hT] at hSvE ⊢; rw [hSvE])
          · cases hOk
      | writeMaskMerge baseId valId mask =>
        simp only [hp, Option.map_map, Function.comp_def] at hOk hTy' hDom' ⊢
        cases hA0 : symIrLookup symSt.vals baseId with
        | none => cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hA0] at hOk
        | some a0 =>
          cases hB0 : symIrLookup symSt.vals valId with
          | none => cases h16 : (inst.ty.scalar == .float16) <;> simp [h16, hA0, hB0] at hOk
          | some b0 =>
            by_cases h16 : (inst.ty.scalar == .float16) = true
            · simp only [h16, ↓reduceIte, hA0, hB0] at hOk hTy' hDom' ⊢
              exact hBind inst.result _ _
                (symVWf_symWriteMaskMerge (hValsWf baseId a0 hA0) (hValsWf valId b0 hB0))
                (by rw [evalSymS_symWriteMaskMerge, hValsEq baseId a0 hA0, hValsEq valId b0 hB0]) hTy' hDom'
            · simp only [h16, Bool.false_eq_true, ↓reduceIte, hA0, hB0, Option.map_some] at hOk hTy' hDom' ⊢
              let av := match m.insts[baseId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => a0.map (SymS.un .fpExt) | _ => a0
              let bv := match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => b0.map (SymS.un .fpExt) | _ => b0
              have hAvE := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq baseId av (by simp [hA0, av])
              have hBvE := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq valId bv (by simp [hB0, bv])
              dsimp only [av] at hAvE
              dsimp only [bv] at hBvE
              exact hBind inst.result _ _
                (symVWf_symWriteMaskMerge (symVWf_rdF32 m symSt.vals hValsWf baseId av (by simp [hA0, av])) (symVWf_rdF32 m symSt.vals hValsWf valId bv (by simp [hB0, bv])))
                (by rw [evalSymS_symWriteMaskMerge]
                    have hAEq : evalSymV O mm env irE hist (match m.insts[baseId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => a0.map (SymS.un .fpExt) | _ => a0) =
                        (match m.insts[baseId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => (irSt.vals baseId).map (toF32 O) | _ => irSt.vals baseId) := by
                      cases hT : m.insts[baseId]?.map (fun x : IrInst => x.ty.scalar) with
                      | none => simp only [hT] at hAvE ⊢; exact hAvE
                      | some sc => cases sc <;> (simp only [hT] at hAvE ⊢; exact hAvE)
                    have hBEq : evalSymV O mm env irE hist (match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => b0.map (SymS.un .fpExt) | _ => b0) =
                        (match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => (irSt.vals valId).map (toF32 O) | _ => irSt.vals valId) := by
                      cases hT : m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
                      | none => simp only [hT] at hBvE ⊢; exact hBvE
                      | some sc => cases sc <;> (simp only [hT] at hBvE ⊢; exact hBvE)
                    exact (by
                      have h1 := hAEq
                      have h2 := hBEq
                      cases hT1 : m.insts[baseId]?.map (fun x : IrInst => x.ty.scalar) with
                      | none =>
                        simp only [hT1] at h1 ⊢
                        cases hT2 : m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
                        | none => simp only [hT2] at h2 ⊢; rw [h1, h2]
                        | some sc2 => cases sc2 <;> (simp only [hT2] at h2 ⊢; rw [h1, h2])
                      | some sc1 =>
                        cases sc1 <;> (
                          simp only [hT1] at h1 ⊢
                          cases hT2 : m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
                          | none => simp only [hT2] at h2 ⊢; rw [h1, h2]
                          | some sc2 => cases sc2 <;> (simp only [hT2] at h2 ⊢; rw [h1, h2]))))
                hTy' hDom'
      | sampleTex sid kind coordId biasOpt ddxOpt ddyOpt proj flip2D =>
        simp only [hp, Option.map_map, Function.comp_def] at hOk hTy' hDom' ⊢
        exact symExecIrInst_sound_sampleTex O mm env m irE sc0 symSt irSt inst
          sid kind coordId biasOpt ddxOpt ddyOpt proj flip2D hSmpLen hTcLen hSymOk
          ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
          hOk hTy' hDom'
      | storeOutput outId valId =>
        simp only [hp, Option.map_map, Function.comp_def] at hOk hTy' hDom' ⊢
        let fieldIdx := (m.toCfg.outputs[outId]?.map (·.outFieldIdx)).getD outId
        let outScalar := (m.toCfg.outputs[outId]?.map (·.ty.scalar)).getD .float32
        by_cases h16 : (outScalar == .float16) = true
        · dsimp only [outScalar] at h16
          simp only [h16, ↓reduceIte] at hOk ⊢
          cases hV0 : symIrLookup symSt.vals valId with
          | none => simp [hV0] at hOk
          | some v0 =>
            simp only [hV0, Option.map_some] at hOk ⊢
            let outV := match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with | some .float32 => v0.map (SymS.un .fpTrunc) | _ => v0
            refine ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, ?_, ?_, hDiscEq⟩
            · intro e he; simp at he
              rcases he with ⟨hOld, _⟩ | rfl
              · exact hOutWf e hOld
              · exact symVWf_rdF16 m symSt.vals hValsWf valId outV (by simp [hV0, outV])
            · have hOutVE := evalSymV_rdF16 O mm env irE hist m symSt.vals irSt.vals hValsEq valId outV (by simp [hV0, outV])
              dsimp only [outV] at hOutVE
              dsimp only
              rw [List.map_append, List.map_cons, List.map_nil, ← hOutEq,
                  list_map_filter_fst (fun k => k != fieldIdx) (evalSymV O mm env irE hist)]
              have hEqV : evalSymV O mm env irE hist (match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with | some .float32 => v0.map (SymS.un .fpTrunc) | _ => v0) =
                  match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with | some .float32 => (irSt.vals valId).map (toF16 O) | _ => irSt.vals valId := by
                cases hT : m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
                | none => simpa [hT] using hOutVE | some s => cases s <;> simpa [hT] using hOutVE
              exact congrArg (List.append _) (congrArg (fun x => [(fieldIdx, x)]) hEqV)
        · dsimp only [outScalar] at h16
          simp only [h16, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
          by_cases h32 : (outScalar == .float32) = true
          · dsimp only [outScalar] at h32
            simp only [h32, ↓reduceIte] at hOk ⊢
            cases hV0 : symIrLookup symSt.vals valId with
            | none => simp [hV0] at hOk
            | some v0 =>
              simp only [hV0, Option.map_some] at hOk ⊢
              let outV := match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => v0.map (SymS.un .fpExt) | _ => v0
              refine ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, ?_, ?_, hDiscEq⟩
              · intro e he; simp at he
                rcases he with ⟨hOld, _⟩ | rfl
                · exact hOutWf e hOld
                · exact symVWf_rdF32 m symSt.vals hValsWf valId outV (by simp [hV0, outV])
              · have hOutVE := evalSymV_rdF32 O mm env irE hist m symSt.vals irSt.vals hValsEq valId outV (by simp [hV0, outV])
                dsimp only [outV] at hOutVE
                dsimp only
                rw [List.map_append, List.map_cons, List.map_nil, ← hOutEq,
                    list_map_filter_fst (fun k => k != fieldIdx) (evalSymV O mm env irE hist)]
                have hEqV : evalSymV O mm env irE hist (match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => v0.map (SymS.un .fpExt) | _ => v0) =
                    match m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with | some .float16 => (irSt.vals valId).map (toF32 O) | _ => irSt.vals valId := by
                  cases hT : m.insts[valId]?.map (fun x : IrInst => x.ty.scalar) with
                  | none => simpa [hT] using hOutVE | some s => cases s <;> simpa [hT] using hOutVE
                exact congrArg (List.append _) (congrArg (fun x => [(fieldIdx, x)]) hEqV)
          · dsimp only [outScalar] at h32
            simp only [h32, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
            cases hV : symIrLookup symSt.vals valId with
            | none => simp [hV] at hOk
            | some outV =>
              simp only [hV] at hOk ⊢
              refine ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, ?_, ?_, hDiscEq⟩
              · intro e he; simp at he
                rcases he with ⟨hOld, _⟩ | rfl
                · exact hOutWf e hOld
                · exact hValsWf valId outV hV
              · dsimp only
                rw [List.map_append, List.map_cons, List.map_nil, hValsEq valId outV hV,
                    ← hOutEq, list_map_filter_fst (fun k => k != fieldIdx) (evalSymV O mm env irE hist)]
      | storeScratch sid idxId valId mask =>
        simp only [hp, Option.map_map, Function.comp_def] at hOk hScF32' ⊢
        exact symExecIrInst_sound_storeScratch O mm env m irE sc0 symSt irSt sid idxId valId mask
          ⟨hLogWf, hValsWf, hValsEq, hScEq, hScLen, hScF32, hTy, hDom, hOutWf, hOutEq, hDiscEq⟩
          hOk hScF32'

theorem symExecIrBlock_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (m : IrModule) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (hTypeWf : checkIrTypeWf m = true)
    (hEnv : envWellTyped O m.toCfg env)
    (hInLen : ∀ iid info, m.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes)
    (prevBb : Nat) (irSeed : List (Nat × SymV)) (irSt0 : IrExecState)
    (insts : List Nat)
    (hSeed : irStateSim O mm env m irE sc0 (initSymIrState irSeed) irSt0)
    (hOk : (symExecIrBlock mm m irSeed insts).ok = true) :
    irStateSim O mm env m irE sc0 (symExecIrBlock mm m irSeed insts)
      (evalIrBlock O mm m env prevBb irSt0 insts) := by
  have hStep : ∀ (xs : List Nat) (symSt : SymIrState) (irSt : IrExecState),
      irStateSim O mm env m irE sc0 symSt irSt →
      (xs.foldl (symExecIrInst mm m) symSt).ok = true →
      irStateSim O mm env m irE sc0 (xs.foldl (symExecIrInst mm m) symSt)
        (xs.foldl (evalIrInst O mm m env prevBb) irSt) := by
    intro xs
    induction xs with
    | nil => intro symSt irSt hSim _; exact hSim
    | cons idx rest ih =>
      intro symSt irSt hSim hFoldOk
      have hHeadOk : (symExecIrInst mm m symSt idx).ok = true := by
        cases h : (symExecIrInst mm m symSt idx).ok with
        | true => rfl
        | false =>
          have hStick : ∀ (ys : List Nat) (s : SymIrState), s.ok = false → (ys.foldl (symExecIrInst mm m) s).ok = false := by
            intro ys; induction ys with
            | nil => intro s hs; exact hs
            | cons y ys ihy =>
              intro s hs; simp only [List.foldl_cons]
              apply ihy; simp [symExecIrInst, hs]
          simp only [List.foldl_cons] at hFoldOk
          rw [hStick rest _ h] at hFoldOk; cases hFoldOk
      simp only [List.foldl_cons] at hFoldOk ⊢
      exact ih _ _ (symExecIrInst_sound O hL mm env m irE sc0 hTypeWf hEnv hInLen prevBb idx symSt irSt hSim hHeadOk) hFoldOk
  exact hStep insts (initSymIrState irSeed) irSt0 hSeed hOk

-- ============================================================================
-- Symbolic `AirBlock` Execution Soundness (`symExecAirBlock_sound`)
-- ============================================================================

def symPtrBankOk (mm : MathMode) (isVs : Bool) (maxConstIdx : Nat) : SymPtr → Prop
  | .constBankDyn idxExpr localExpr bankExpr =>
    maxConstIdx < 256 ∧
    certI32Le (if isVs then 255 else maxConstIdx) idxExpr = true ∧
    (if isVs then
      bankExpr = .tri .select (.bin (.icmp .ult) idxExpr (.leaf (.i32 32)))
        (.bin (.ibin .lshr) idxExpr (.leaf (.i32 3)))
        (.bin (.ibin .add) (.bin (.ibin .lshr) idxExpr (.leaf (.i32 5))) (.leaf (.i32 3))) ∧
      localExpr = symLocalExpr mm true idxExpr
     else
      bankExpr = .bin (.ibin .lshr) idxExpr (.leaf (.i32 5)) ∧
      localExpr = symLocalExpr mm false idxExpr)
  | _ => True

def symValBankOk (mm : MathMode) (isVs : Bool) (maxConstIdx : Nat) : SymVal → Prop
  | .ptr p => symPtrBankOk mm isVs maxConstIdx p
  | _ => True

def scratchLogF32 (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType) :
    List ScratchWrite → Prop
  | [] => True
  | w :: rest =>
    (∀ s ∈ [w.v0, w.v1, w.v2, w.v3], s = sUndef ∨ symInferScalar inTy varTy s = some .float32) ∧
    scratchLogF32 inTy varTy rest

def airStateMatch (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (isVs : Bool) (maxConstIdx : Nat)
    (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (symSt : SymAirState) (airRes : AirTermResult) : Prop :=
  let hist := (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2
  let ver := symSt.scratchLog.length
  scratchLogWf symSt.scratchLog ∧
  scratchLogF32 inTy varTy symSt.scratchLog ∧
  (∀ id sv, symAirLookup? symSt.vals id = some sv → symValWf ver sv ∧ symValBankOk mm isVs maxConstIdx sv) ∧
  match symSt.term with
  | .missing =>
    ∃ airSt, airRes = .cont airSt ∧
      (∀ id sv, symAirLookup? symSt.vals id = some sv → airSt.vals id = evalSymVal O mm env irE hist sv) ∧
      (∀ sid idx, airSt.scratches sid idx = hist sid ver idx) ∧
      (∀ sid idx, (airSt.scratches sid idx).length = 4) ∧
      airSt.discarded = symSt.discarded
  | .br tgt =>
    ∃ airSt, airRes = .jumped airSt tgt ∧
      (∀ id sv, symAirLookup? symSt.vals id = some sv → airSt.vals id = evalSymVal O mm env irE hist sv) ∧
      (∀ sid idx, airSt.scratches sid idx = hist sid ver idx) ∧
      (∀ sid idx, (airSt.scratches sid idx).length = 4) ∧
      airSt.discarded = symSt.discarded
  | .condBr condS tBb eBb =>
    ∃ airSt, airRes = .jumped airSt (match evalSymS O mm env irE hist condS with | .vBool true => tBb | _ => eBb) ∧
      (∀ id sv, symAirLookup? symSt.vals id = some sv → airSt.vals id = evalSymVal O mm env irE hist sv) ∧
      (∀ sid idx, airSt.scratches sid idx = hist sid ver idx) ∧
      (∀ sid idx, (airSt.scratches sid idx).length = 4) ∧
      airSt.discarded = symSt.discarded
  | .ret fields =>
    ∃ airSt, airRes = .returned airSt (fields.map (evalSymV O mm env irE hist)) ∧
      (∀ id sv, symAirLookup? symSt.vals id = some sv → airSt.vals id = evalSymVal O mm env irE hist sv) ∧
      (∀ sid idx, airSt.scratches sid idx = hist sid ver idx) ∧
      (∀ sid idx, (airSt.scratches sid idx).length = 4) ∧
      airSt.discarded = symSt.discarded

theorem symAirScratchLog_ty (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (cfg : IrModuleCfg) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (hEnv : envWellTyped O cfg env)
    (hInTy : ∀ iid t, inTy iid = some t → ∃ info, cfg.inputs[iid]? = some info ∧ t = irInputInfoScalar cfg.isVs info)
    (hVarTy : ∀ id lane, match varTy id with | some t => svalHasScalar t ((irE id).getD lane .vUndef) | none => True)
    (hSc0 : ∀ sid idx lane, svalHasScalar .float32 ((sc0 sid idx).getD lane .vUndef))
    (log : List ScratchWrite) (hLog : scratchLogF32 inTy varTy log) :
    ∀ sid ver idx lane,
      svalHasScalar .float32 (((evalScratchHistory O mm env irE sc0 log).2 sid ver idx).getD lane .vUndef) := by
  apply symAirState_scratch_ty O mm env irE sc0 hSc0 log
  intro w hw s hs hist hHist
  have hMem : ∀ lg, scratchLogF32 inTy varTy lg → w ∈ lg →
      s = sUndef ∨ symInferScalar inTy varTy s = some .float32 := by
    intro lg; induction lg with
    | nil => intro _ hm; cases hm
    | cons hd tl ih =>
      intro hF hm; rcases List.mem_cons.mp hm with rfl | htl
      · exact hF.1 s hs
      · exact ih hF.2 htl
  rcases hMem log hLog hw with rfl | hTy
  · trivial
  · exact evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hHist s .float32 hTy

private theorem evalSymS_localExpr_nonI32 (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (isVs : Bool) (idxExpr : SymS) (hN : ∀ w, evalSymS O mm env irE hist idxExpr ≠ .vI32 w) :
    ∀ w, evalSymS O mm env irE hist (symLocalExpr mm isVs idxExpr) ≠ .vI32 w := by
  unfold symLocalExpr
  cases isVs
  · simp only [Bool.false_eq_true, ↓reduceIte, evalSymS_symIbin, evalSymS, evalSymLeaf, evalSymBinary]
    cases hv : evalSymS O mm env irE hist idxExpr with
    | vI32 u => exact absurd hv (hN u)
    | vBool _ | vF32 _ | vF16 _ | vUndef => intro w hc; cases hc
  · simp only [↓reduceIte, evalSymS_symSelectVal, evalSymS_symIcmp, evalSymS_symIbin,
               evalSymS, evalSymLeaf, evalSymBinary]
    cases hv : evalSymS O mm env irE hist idxExpr with
    | vI32 u => exact absurd hv (hN u)
    | vBool _ | vF32 _ | vF16 _ | vUndef => intro w hc; cases hc

private theorem isZeroF32x4Sym_eq : ∀ {v : SymV}, isZeroF32x4Sym v = true →
    v = [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32]
  | [a, b, c, d], h => by
    have hDec : ∀ x : SymS, (x == sF32 bitsZeroF32) = true → x = sF32 bitsZeroF32 := by
      intro x hx
      cases x with
      | leaf l =>
        cases l with
        | f32 bits =>
          have hb : bits = bitsZeroF32 := by
            have : (bits == bitsZeroF32) = true := hx
            exact eq_of_beq this
          subst hb; rfl
        | _ => cases hx
      | _ => cases hx
    unfold isZeroF32x4Sym at h
    have hList : ∀ (xs ys : List SymS), (xs == ys) = true →
        xs.length = ys.length ∧ ∀ x y, (x, y) ∈ xs.zip ys → (x == y) = true := by
      intro xs; induction xs with
      | nil => intro ys he; cases ys with | nil => exact ⟨rfl, fun _ _ h => by simp at h⟩ | cons _ _ => cases he
      | cons x xr ih =>
        intro ys he; cases ys with
        | nil => cases he
        | cons y yr =>
          change ((x == y) && (xr == yr)) = true at he
          rcases Bool.and_eq_true _ _ |>.mp he with ⟨hxy, hrest⟩
          rcases ih yr hrest with ⟨hl, hr⟩
          refine ⟨congrArg Nat.succ hl, ?_⟩
          intro p q hpq; simp only [List.zip_cons_cons, List.mem_cons] at hpq
          rcases hpq with hEq | hIn
          · injection hEq with h1 h2; subst h1; subst h2; exact hxy
          · exact hr p q hIn
    have hZip := (hList _ _ h).2
    rw [hDec a (hZip _ _ (by simp)), hDec b (hZip _ _ (by simp)),
        hDec c (hZip _ _ (by simp)), hDec d (hZip _ _ (by simp))]
  | [], h | [_], h | [_, _], h | [_, _, _], h | _ :: _ :: _ :: _ :: _ :: _, h => by
    simp [isZeroF32x4Sym] at h

private theorem fcmp_ofCode_implies_icmp_none (c : Nat) (fp : FcmpPred)
    (h : FcmpPred.ofCode? c = some fp) : IcmpPred.ofCode? c = none := by
  match c with
  | 1 | 2 | 3 | 4 | 5 | 6 | 14 => decide
  | 0 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | _ + 15 => simp [FcmpPred.ofCode?] at h

private theorem symValBankOk_symAirCall {mm : MathMode} {vlk : Nat → Nat → Nat} {isVs : Bool} {maxConstIdx : Nat}
    {fnName : String} {args : List SymVal} {res : SymVal}
    (hCall : symAirCall mm vlk fnName args = some (some res)) :
    symValBankOk mm isVs maxConstIdx res := by
  unfold symAirCall at hCall
  by_cases h : (fnName == "air.discard_fragment") = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fabs" = true; · simp only [h, ↓reduceIte] at hCall; split at hCall <;> (simp only [Option.some.injEq] at hCall; subst hCall; trivial)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_rsqrt" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_sqrt" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_exp2" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_log2" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_fract" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_sin" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_cos" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_floor" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_round" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.saturate" = true; · simp only [h, ↓reduceIte] at hCall; split at hCall <;> (simp only [Option.some.injEq] at hCall; subst hCall; trivial)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.dfdx" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.dfdy" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_fmin" = true; · simp only [h, ↓reduceIte] at hCall; split at hCall <;> (simp only [Option.some.injEq] at hCall; subst hCall; trivial)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_fmax" = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fma" = true; · simp only [h, ↓reduceIte] at hCall; split at hCall <;> (simp only [Option.some.injEq] at hCall; subst hCall; trivial)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName == "air.dot.v2f32" || fnName == "air.dot.v2f16") = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName == "air.dot.v3f32" || fnName == "air.dot.v3f16") = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName == "air.dot.v4f32" || fnName == "air.dot.v4f16") = true; · simp [h] at hCall; subst hCall; trivial
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.get_width_" = true
  · simp only [h, ↓reduceIte] at hCall; split at hCall <;> (simp only [Option.some.injEq] at hCall; subst hCall; trivial)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.get_height_" = true
  · simp only [h, ↓reduceIte] at hCall; split at hCall <;> (simp only [Option.some.injEq] at hCall; subst hCall; trivial)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName.startsWith "air.sample_" || fnName.startsWith "air.gather_") = true
  · simp only [h, ↓reduceIte] at hCall
    cases hPtr : (args.getD 0 (.vec [])).asPtr with
    | none => simp only [hPtr, Option.some.injEq] at hCall; subst hCall; trivial
    | some p =>
      simp only [hPtr] at hCall
      cases p with
      | texture idx isD isSh isHf tt =>
        by_cases hG : fnName.startsWith "air.gather_" = true
        · simp only [hG, ↓reduceIte] at hCall
          by_cases hC : (args.getD (if isD then 3 else 2) (.vec [])).asVec.length ≤ 4
          · simp only [hC, ↓reduceIte, Option.some.injEq] at hCall; subst hCall; trivial
          · simp only [hC, ↓reduceIte] at hCall; cases hCall
        · simp only [hG, Bool.false_eq_true, ↓reduceIte] at hCall
          cases isSh
          · simp only [Bool.false_eq_true, ↓reduceIte] at hCall
            by_cases hGr : (fnName.splitOn "_grad").length > 1
            · simp only [hGr, ↓reduceIte] at hCall
              let cIdx := if isD then 3 else 2
              by_cases hC : (decide ((args.getD cIdx (.vec [])).asVec.length ≤ 4) &&
                  decide (0 < (args.getD (cIdx + 1) (.vec [])).asVec.length) &&
                  ((args.getD (cIdx + 1) (.vec [])).asVec.length == (args.getD (cIdx + 2) (.vec [])).asVec.length) &&
                  decide ((args.getD (cIdx + 1) (.vec [])).asVec.length ≤ 3)) = true
              · simp only [cIdx] at hC; simp only [hC, ↓reduceIte, Option.some.injEq] at hCall; subst hCall; trivial
              · simp only [cIdx] at hC; simp only [hC, Bool.false_eq_true, ↓reduceIte] at hCall; cases hCall
            · simp only [hGr, ↓reduceIte] at hCall
              let cIdx := if isD then 3 else 2
              let isLodIdx := if tt == TexType.cube then 3 else (if isD then 6 else 5)
              by_cases hC : (decide ((args.getD cIdx (.vec [])).asVec.length ≤ 4) &&
                  isBoolConstSym ((args.getD isLodIdx (.vec [])).asVec.getD 0 sUndef)) = true
              · simp only [cIdx, isLodIdx] at hC; simp only [hC, ↓reduceIte, Option.some.injEq] at hCall; subst hCall; trivial
              · simp only [cIdx, isLodIdx] at hC; simp only [hC, Bool.false_eq_true, ↓reduceIte] at hCall; cases hCall
          · simp only [↓reduceIte] at hCall
            by_cases hC : ((args.getD 3 (.vec [])).asVec.length ≤ 4) = true ∧
                isBoolConstSym ((args.getD 7 (.vec [])).asVec.getD 0 sUndef) = true
            · simp only [hC.1, hC.2, decide_true, Bool.and_self, ↓reduceIte, Option.some.injEq] at hCall
              subst hCall; trivial
            · have hF : (decide ((args.getD 3 (.vec [])).asVec.length ≤ 4) &&
                  isBoolConstSym ((args.getD 7 (.vec [])).asVec.getD 0 sUndef)) = false := by
                cases h1 : decide ((args.getD 3 (.vec [])).asVec.length ≤ 4) <;>
                cases h2 : isBoolConstSym ((args.getD 7 (.vec [])).asVec.getD 0 sUndef) <;> simp_all
              simp only [hF, Bool.false_eq_true, ↓reduceIte] at hCall; cases hCall
      | _ => simp only [Option.some.injEq] at hCall; subst hCall; trivial
  · simp [h] at hCall

private theorem symAirCall_not_some_none {mm : MathMode} {vlk : Nat → Nat → Nat} {fnName : String} {args : List SymVal}
    (hDisc : (fnName == "air.discard_fragment") = false)
    (hCall : symAirCall mm vlk fnName args = some none) : False := by
  unfold symAirCall at hCall
  by_cases h : (fnName == "air.discard_fragment") = true
  · rw [h] at hDisc; cases hDisc
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fabs" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_rsqrt" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_sqrt" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_exp2" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_log2" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_fract" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_sin" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_cos" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_floor" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_round" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.saturate" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.dfdx" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.dfdy" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_fmin" = true; · simp only [h, ↓reduceIte] at hCall; split at hCall <;> cases hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fast_fmax" = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.fma" = true; · simp only [h, ↓reduceIte] at hCall; split at hCall <;> cases hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName == "air.dot.v2f32" || fnName == "air.dot.v2f16") = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName == "air.dot.v3f32" || fnName == "air.dot.v3f16") = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName == "air.dot.v4f32" || fnName == "air.dot.v4f16") = true; · simp [h] at hCall
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.get_width_" = true
  · simp only [h, ↓reduceIte] at hCall
    cases hP : (args.getD 0 (.vec [])).asPtr with
    | none => rw [hP] at hCall; cases hCall
    | some p => cases p <;> (rw [hP] at hCall; cases hCall)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : fnName.startsWith "air.get_height_" = true
  · simp only [h, ↓reduceIte] at hCall
    cases hP : (args.getD 0 (.vec [])).asPtr with
    | none => rw [hP] at hCall; cases hCall
    | some p => cases p <;> (rw [hP] at hCall; cases hCall)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall
  by_cases h : (fnName.startsWith "air.sample_" || fnName.startsWith "air.gather_") = true
  · simp only [h, ↓reduceIte] at hCall
    cases hPtr : (args.getD 0 (.vec [])).asPtr with
    | none => rw [hPtr] at hCall; cases hCall
    | some p =>
      simp only [hPtr] at hCall
      cases p with
      | texture _ isD isSh _ tt =>
        by_cases hG : fnName.startsWith "air.gather_" = true
        · simp only [hG, ↓reduceIte] at hCall
          by_cases hC : (args.getD (if isD then 3 else 2) (.vec [])).asVec.length ≤ 4
          · simp only [hC, ↓reduceIte] at hCall; cases hCall
          · simp only [hC, ↓reduceIte] at hCall; cases hCall
        · simp only [hG, Bool.false_eq_true, ↓reduceIte] at hCall
          cases isSh
          · simp only [Bool.false_eq_true, ↓reduceIte] at hCall
            by_cases hGr : (fnName.splitOn "_grad").length > 1
            · simp only [hGr, ↓reduceIte] at hCall
              let cIdx := if isD then 3 else 2
              by_cases hC : (decide ((args.getD cIdx (.vec [])).asVec.length ≤ 4) &&
                  decide (0 < (args.getD (cIdx + 1) (.vec [])).asVec.length) &&
                  ((args.getD (cIdx + 1) (.vec [])).asVec.length == (args.getD (cIdx + 2) (.vec [])).asVec.length) &&
                  decide ((args.getD (cIdx + 1) (.vec [])).asVec.length ≤ 3)) = true
              · simp only [cIdx] at hC; simp only [hC, ↓reduceIte] at hCall; cases hCall
              · simp only [cIdx] at hC; simp only [hC, Bool.false_eq_true, ↓reduceIte] at hCall; cases hCall
            · simp only [hGr, ↓reduceIte] at hCall
              let cIdx := if isD then 3 else 2
              let isLodIdx := if tt == TexType.cube then 3 else (if isD then 6 else 5)
              by_cases hC : (decide ((args.getD cIdx (.vec [])).asVec.length ≤ 4) &&
                  isBoolConstSym ((args.getD isLodIdx (.vec [])).asVec.getD 0 sUndef)) = true
              · simp only [cIdx, isLodIdx] at hC; simp only [hC, ↓reduceIte] at hCall; cases hCall
              · simp only [cIdx, isLodIdx] at hC; simp only [hC, Bool.false_eq_true, ↓reduceIte] at hCall; cases hCall
          · simp only [↓reduceIte] at hCall
            by_cases hC : (decide ((args.getD 3 (.vec [])).asVec.length ≤ 4) &&
                isBoolConstSym ((args.getD 7 (.vec [])).asVec.getD 0 sUndef)) = true
            · simp only [hC, ↓reduceIte] at hCall; cases hCall
            · simp only [hC, Bool.false_eq_true, ↓reduceIte] at hCall; cases hCall
      | _ => simp at hCall
  · simp [h] at hCall

private theorem scalarBool_evalSymVal_ptr (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (p : SymPtr) :
    scalarBool (evalSymVal O mm env irE hist (.ptr p)).asVec 0 = false := by
  unfold evalSymVal scalarBool; dsimp only
  cases evalSymPtr O mm env irE hist p <;> rfl

private theorem symExecAirInst_sound_aux (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (cfg : IrModuleCfg) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (isVs isEntryBlock : Bool) (maxConstIdx : Nat)
    (vlk : Nat → Nat → Nat) (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (hEnv : envWellTyped O cfg env)
    (hInTy : ∀ iid t, inTy iid = some t → ∃ info, cfg.inputs[iid]? = some info ∧ t = irInputInfoScalar cfg.isVs info)
    (hVarTy : ∀ id lane, match varTy id with | some t => svalHasScalar t ((irE id).getD lane .vUndef) | none => True)
    (hSc0 : ∀ sid idx lane, svalHasScalar .float32 ((sc0 sid idx).getD lane .vUndef))
    (hScZero : isEntryBlock = true → ∀ sid idx, sc0 sid idx = [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32])
    (hVlk : vlkSound O irE vlk)
    (prevEmitBb : Nat) (symSt : SymAirState) (airSt : AirExecState) (inst : AirInst)
    (hMiss : symSt.term = .missing)
    (hMatch : airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy symSt (.cont airSt))
    (hOk : (symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy symSt inst).ok = true) :
    airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy
      (symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy symSt inst)
      (evalAirInst O mm isVs env prevEmitBb airSt inst) := by
  have hSymOk : symSt.ok = true := by
    cases h : symSt.ok with
    | true => rfl
    | false => simp [symExecAirInst, h] at hOk
  rcases hMatch with ⟨hLogWf, hLogF32, hValsWf, hBody⟩
  simp only [hMiss] at hBody
  rcases hBody with ⟨airSt', hEqCont, hValsEq, hScEq, hScLen, hDiscEq⟩
  injection hEqCont with hStEq; subst hStEq
  let hist := (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2
  let ver := symSt.scratchLog.length
  have hScTy := symAirScratchLog_ty O mm env cfg irE sc0 inTy varTy hEnv hInTy hVarTy hSc0 symSt.scratchLog hLogF32
  have hBind : ∀ (sv : SymVal) (av : AirVal),
      symValWf ver sv → symValBankOk mm isVs maxConstIdx sv →
      evalSymVal O mm env irE hist sv = av →
      airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy
        (match inst.result with
         | some rid =>
           { vals := symAirSet symSt.vals rid sv, scratchLog := symSt.scratchLog,
             term := .missing, discarded := symSt.discarded, ok := true }
         | none => symSt)
        (.cont (match inst.result with
         | some rid => { airSt with vals := setAirVal airSt.vals rid av }
         | none => airSt)) := by
    intro sv av hsw hsb hse
    cases inst.result with
    | none =>
      refine ⟨hLogWf, hLogF32, hValsWf, ?_⟩
      simp only [hMiss]
      exact ⟨airSt, rfl, hValsEq, hScEq, hScLen, hDiscEq⟩
    | some rid =>
      refine ⟨hLogWf, hLogF32, ?_, ?_⟩
      · intro id v hl
        rcases symAirLookup_set_cases symSt.vals rid id sv v hl with ⟨_, rfl⟩ | ⟨_, hOld⟩
        · exact ⟨hsw, hsb⟩
        · exact hValsWf id v hOld
      · refine ⟨{ airSt with vals := setAirVal airSt.vals rid av }, rfl, ?_, hScEq, hScLen, hDiscEq⟩
        intro id v hl
        rcases symAirLookup_set_cases symSt.vals rid id sv v hl with ⟨rfl, rfl⟩ | ⟨hne, hOld⟩
        · simpa [setAirVal] using hse.symm
        · simp [setAirVal, beq_false_of_ne hne, hValsEq id v hOld]
  have hRuLen := hEnv.1
  have hCfLen := hEnv.2.2.2.2.1
  unfold symExecAirInst at hOk ⊢
  unfold evalAirInst at ⊢
  simp only [hSymOk, Bool.not_true, Bool.false_eq_true, ↓reduceIte, hMiss] at hOk ⊢
  cases hop : inst.op with
  | phi _ => simp [hop] at hOk
  | br tgt =>
    simp only [hop] at hOk ⊢
    exact ⟨hLogWf, hLogF32, hValsWf, airSt, rfl, hValsEq, hScEq, hScLen, hDiscEq⟩
  | ret aggId =>
    simp only [hop] at hOk ⊢
    cases hA : symAirLookup? symSt.vals aggId with
    | none => simp [hA] at hOk
    | some av =>
      simp only [hA] at hOk ⊢
      refine ⟨hLogWf, hLogF32, hValsWf, airSt, ?_, hValsEq, hScEq, hScLen, hDiscEq⟩
      congr 1
      rw [hValsEq aggId av hA]
      cases av with
      | agg _ | vec _ => rfl
      | ptr p => simp only [evalSymVal, SymVal.asAgg]; cases evalSymPtr O mm env irE hist p <;> rfl
  | condBr condId tBb eBb =>
    simp only [hop] at hOk ⊢
    cases hC : symAirLookup? symSt.vals condId with
    | none => simp [hC] at hOk
    | some cv =>
      simp only [hC] at hOk ⊢
      refine ⟨hLogWf, hLogF32, hValsWf, airSt, ?_, hValsEq, hScEq, hScLen, hDiscEq⟩
      congr 1
      rw [hValsEq condId cv hC]
      cases cv with
      | vec v =>
        simp only [evalSymVal, AirVal.asVec, SymVal.asVec, scalarBool]
        cases v with
        | nil => simp [List.getD, evalSymS, evalSymLeaf, evalSymV]
        | cons x xr =>
          simp only [evalSymV, List.map_cons, List.getElem?_cons_zero, List.getD, Option.getD_some]
          cases evalSymS O mm env irE hist x with
          | vBool b => cases b <;> rfl
          | _ => rfl
      | agg _ => simp [evalSymVal, AirVal.asVec, SymVal.asVec, scalarBool, List.getD, evalSymS, evalSymLeaf]
      | ptr p =>
        rw [scalarBool_evalSymVal_ptr]
        simp [SymVal.asVec, evalSymS, evalSymLeaf, List.getD]
  | alloca sid _ =>
    simp only [hop] at hOk ⊢
    exact hBind (.ptr (.scratch sid (sI32 0))) (.ptr (.scratch sid 0 false)) trivial trivial rfl
  | binop code lhs rhs fmf =>
    simp only [hop] at hOk ⊢
    cases hL' : symAirLookup? symSt.vals lhs with
    | none => simp [hL'] at hOk
    | some lv =>
      cases hR' : symAirLookup? symSt.vals rhs with
      | none => simp [hL', hR'] at hOk
      | some rv =>
        simp only [hL', hR'] at hOk ⊢
        let fm := (fmf != 0)
        let arcpOnly := (fmf == 16)
        let res := List.zipWith (symAirBinopLane mm vlk inTy varTy code fm arcpOnly) lv.asVec rv.asVec
        by_cases hAll : res.all Option.isSome = true
        · dsimp only [res, fm, arcpOnly] at hAll
          simp only [hAll, ↓reduceIte] at hOk ⊢
          have hLvW : symVWf ver lv.asVec := by
            have := (hValsWf lhs lv hL').1; cases lv <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
          have hRvW : symVWf ver rv.asVec := by
            have := (hValsWf rhs rv hR').1; cases rv <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
          have hLvE : (airSt.vals lhs).asVec = evalSymV O mm env irE hist lv.asVec := by
            rw [hValsEq lhs lv hL']; cases lv with
            | vec _ | agg _ => rfl
            | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
          have hRvE : (airSt.vals rhs).asVec = evalSymV O mm env irE hist rv.asVec := by
            rw [hValsEq rhs rv hR']; cases rv with
            | vec _ | agg _ => rfl
            | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
          apply hBind (.vec (res.map (fun o => o.getD sUndef))) _ _ _ _
          · intro s hs; simp only [List.mem_map] at hs
            rcases hs with ⟨o, ho, rfl⟩
            have hSome := List.all_eq_true.mp hAll o ho
            cases o with
            | none => simp at hSome
            | some r =>
              rcases mem_zipWith_of_mem ho with ⟨a, ha, b, hb, hr⟩
              have haw := hLvW a ha; have hbw := hRvW b hb
              unfold symAirBinopLane at hr
              by_cases hU : a = sUndef ∨ b = sUndef
              · simp only [hU, ↓reduceIte, Option.some.injEq] at hr; subst hr; trivial
              · simp only [hU, ↓reduceIte] at hr
                by_cases hB : symInferScalar inTy varTy a = some .bool ∧ symInferScalar inTy varTy b = some .bool
                · simp only [hB, and_self, ↓reduceIte] at hr
                  match code with
                  | 10 | 11 => simp only [Option.some.injEq] at hr; subst hr; exact ⟨haw, hbw⟩
                  | 12 => simp only [Option.some.injEq] at hr; subst hr; exact symSWf_mkBoolXor haw hbw
                  | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | _ + 13 =>
                    simp only [Option.some.injEq] at hr; subst hr; trivial
                · simp only [hB, ↓reduceIte] at hr
                  by_cases hI : (symInferScalar inTy varTy a = some .int32 ∨ symInferScalar inTy varTy a = some .uint32) ∧
                      (symInferScalar inTy varTy b = some .int32 ∨ symInferScalar inTy varTy b = some .uint32)
                  · simp only [hI, and_self, ↓reduceIte] at hr
                    match code with
                    | 0 | 1 | 2 | 3 | 7 | 8 | 9 | 10 | 11 | 12 =>
                      simp only [Option.some.injEq] at hr; subst hr; exact symSWf_symIbin haw hbw
                    | 4 | 5 | 6 | _ + 13 => simp only [Option.some.injEq] at hr; subst hr; trivial
                  · simp only [hI, ↓reduceIte] at hr
                    by_cases hF : symInferScalar inTy varTy a = some .float32 ∧ symInferScalar inTy varTy b = some .float32
                    · simp only [hF, and_self, ↓reduceIte] at hr
                      match code with
                      | 0 => simp only [Option.some.injEq] at hr; subst hr; exact ⟨haw, hbw⟩
                      | 2 => simp only [Option.some.injEq] at hr; subst hr; exact symSWf_mkFmul (mm := mm) haw hbw
                      | 1 => simp only [Option.some.injEq] at hr; subst hr; exact symSWf_mkFsub haw hbw
                      | 4 =>
                        cases hArcp : arcpOnly
                        · simp only [hArcp, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hr
                          subst hr; exact symSWf_mkFdiv haw hbw
                        · simp only [hArcp, ↓reduceIte] at hr
                          cases hmm : (mm == .fastMath)
                          · simp [hmm] at hr
                          · simp only [hmm, ↓reduceIte, Option.some.injEq] at hr
                            subst hr; exact ⟨haw, hbw⟩
                      | 3 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | _ + 13 =>
                        simp only [Option.some.injEq] at hr; subst hr; trivial
                    · simp only [hF, ↓reduceIte] at hr
                      by_cases hF16 : symInferScalar inTy varTy a = some .float16 ∧ symInferScalar inTy varTy b = some .float16
                      · simp only [hF16, and_self, ↓reduceIte] at hr
                        match code with
                        | 0 | 2 => simp only [Option.some.injEq] at hr; subst hr; exact ⟨haw, hbw⟩
                        | 1 => simp only [Option.some.injEq] at hr; subst hr; exact symSWf_mkFsub16 haw hbw
                        | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | _ + 13 =>
                          simp only [Option.some.injEq] at hr; subst hr; trivial
                      · simp only [hF16, ↓reduceIte] at hr; cases hr
          · trivial
          · simp only [evalSymVal, hLvE, hRvE]
            congr 1
            have hAux : ∀ (xs ys : SymV),
                (List.zipWith (symAirBinopLane mm vlk inTy varTy code fm arcpOnly) xs ys).all Option.isSome = true →
                evalSymV O mm env irE hist ((List.zipWith (symAirBinopLane mm vlk inTy varTy code fm arcpOnly) xs ys).map (fun o => o.getD sUndef)) =
                List.zipWith (fun x y => evalAirBinopCode O code fm arcpOnly x y)
                  (evalSymV O mm env irE hist xs) (evalSymV O mm env irE hist ys) := by
              intro xs; induction xs with
              | nil => intro _ _; rfl
              | cons x xr ih =>
                intro ys hA; cases ys with
                | nil => rfl
                | cons y yr =>
                  simp only [List.zipWith_cons_cons, List.all_cons, Bool.and_eq_true] at hA
                  simp only [List.zipWith_cons_cons, List.map_cons, evalSymV]
                  cases ho : symAirBinopLane mm vlk inTy varTy code fm arcpOnly x y with
                  | none => rw [ho] at hA; cases hA.1
                  | some r =>
                    simp only [Option.getD_some]
                    rw [evalSymS_symAirBinopLane O hL mm env cfg irE hist vlk inTy varTy hVlk hEnv hInTy hVarTy hScTy code fm arcpOnly x y r ho]
                    exact congrArg (List.cons _) (ih yr hA.2)
            exact hAux lv.asVec rv.asVec hAll
        · dsimp only [res, fm, arcpOnly] at hAll
          simp only [hAll, Bool.false_eq_true, ↓reduceIte] at hOk
  | cast src castOp dstScalar _ =>
    simp only [hop] at hOk ⊢
    cases hS : symAirLookup? symSt.vals src with
    | none => simp [hS] at hOk
    | some sv =>
      simp only [hS] at hOk ⊢
      have ⟨hSw, hSb⟩ := hValsWf src sv hS
      have hSe := hValsEq src sv hS
      cases sv with
      | ptr p =>
        cases hp' : evalSymPtr O mm env irE hist p with
        | none =>
          have hSe' : airSt.vals src = .vec [] := by rw [hSe]; dsimp only [evalSymVal]; rw [hp']
          rw [hSe']; dsimp only
          exact hBind (.ptr p) (.vec []) hSw hSb (by dsimp only [evalSymVal]; rw [hp'])
        | some ap =>
          have hSe' : airSt.vals src = .ptr ap := by rw [hSe]; dsimp only [evalSymVal]; rw [hp']
          rw [hSe']; dsimp only
          exact hBind (.ptr p) (.ptr ap) hSw hSb (by dsimp only [evalSymVal]; rw [hp'])
      | agg fs =>
        rw [hSe]; dsimp only
        exact hBind (.agg fs) (.agg (fs.map (evalSymV O mm env irE hist))) hSw hSb rfl
      | vec v =>
        rw [hSe]; dsimp only
        apply hBind (.vec (v.map (symAirCastLane castOp dstScalar)))
          (.vec ((evalSymV O mm env irE hist v).map (evalAirCast O castOp dstScalar))) _ trivial _
        · intro s hs; simp at hs; rcases hs with ⟨t, ht, rfl⟩
          have htw : symSWf ver t := hSw t ht
          unfold symAirCastLane
          cases CastOp.ofCode? castOp with
          | none => exact htw
          | some co =>
            cases co with
            | fpToSi | uiToFp | siToFp | fpTrunc | fpExt => exact htw
            | bitcast =>
              dsimp only
              split
              · exact symSWf_symBitcastToI32 htw
              · split
                · exact symSWf_symBitcastToF32 htw
                · exact htw
        · simp only [evalSymVal, evalSymV, List.map_map, Function.comp_def]
          congr 1; apply List.map_congr_left
          intro t _; exact evalSymS_symAirCastLane O mm env irE hist castOp dstScalar t
  | extractElt vec idx =>
    simp only [hop] at hOk ⊢
    cases hV : symAirLookup? symSt.vals vec with
    | none => simp [hV] at hOk
    | some vv =>
      cases hI : symAirLookup? symSt.vals idx with
      | none => simp [hV, hI] at hOk
      | some iv =>
        simp only [hV, hI] at hOk ⊢
        cases hG : iv.asVec.getD 0 sUndef with
        | leaf l =>
          cases l with
          | i32 i =>
            have hVvW : symVWf ver vv.asVec := by
              have := (hValsWf vec vv hV).1; cases vv <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
            have hVvE : (airSt.vals vec).asVec = evalSymV O mm env irE hist vv.asVec := by
              rw [hValsEq vec vv hV]; cases vv with
              | vec _ | agg _ => rfl
              | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
            have hIv0 : scalarI32 (airSt.vals idx).asVec 0 = i := by
              have hIvE : (airSt.vals idx).asVec = evalSymV O mm env irE hist iv.asVec := by
                rw [hValsEq idx iv hI]; cases iv with
                | vec _ | agg _ => rfl
                | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
              rw [hIvE]; unfold scalarI32
              cases hcs : iv.asVec with
              | nil => simp [hcs, List.getD] at hG
              | cons x xr => simp [hcs, List.getD] at hG; subst hG; rfl
            apply hBind (.vec [vv.asVec.getD i.toNat sUndef]) _ _ trivial _
            · intro s hs; simp at hs; subst hs; exact symSWf_getD hVvW i.toNat
            · simp only [evalSymVal, evalSymV, List.map_cons, List.map_nil, hVvE, hIv0, ← evalSymS_getD_map]
          | _ => simp only [hG] at hOk; cases hOk
        | _ => simp only [hG] at hOk; cases hOk
  | insertElt vec elem idx =>
    simp only [hop] at hOk ⊢
    cases hV : symAirLookup? symSt.vals vec with
    | none => simp [hV] at hOk
    | some vv =>
      cases hE : symAirLookup? symSt.vals elem with
      | none => simp [hV, hE] at hOk
      | some ev =>
        cases hI : symAirLookup? symSt.vals idx with
        | none => simp [hV, hE, hI] at hOk
        | some iv =>
          simp only [hV, hE, hI] at hOk ⊢
          cases hG : iv.asVec.getD 0 sUndef with
          | leaf l =>
            cases l with
            | i32 i =>
              have hVvW : symVWf ver vv.asVec := by
                have := (hValsWf vec vv hV).1; cases vv <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
              have hEvW : symVWf ver ev.asVec := by
                have := (hValsWf elem ev hE).1; cases ev <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
              have hVvE : (airSt.vals vec).asVec = evalSymV O mm env irE hist vv.asVec := by
                rw [hValsEq vec vv hV]; cases vv with
                | vec _ | agg _ => rfl
                | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
              have hEvE : (airSt.vals elem).asVec = evalSymV O mm env irE hist ev.asVec := by
                rw [hValsEq elem ev hE]; cases ev with
                | vec _ | agg _ => rfl
                | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
              have hIv0 : scalarI32 (airSt.vals idx).asVec 0 = i := by
                have hIvE : (airSt.vals idx).asVec = evalSymV O mm env irE hist iv.asVec := by
                  rw [hValsEq idx iv hI]; cases iv with
                  | vec _ | agg _ => rfl
                  | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
                rw [hIvE]; unfold scalarI32
                cases hcs : iv.asVec with
                | nil => simp [hcs, List.getD] at hG
                | cons x xr => simp [hcs, List.getD] at hG; subst hG; rfl
              apply hBind (.vec (vv.asVec.set i.toNat (ev.asVec.getD 0 sUndef))) _ _ trivial _
              · exact symVWf_set hVvW i.toNat (symSWf_getD hEvW 0)
              · simp only [evalSymVal, evalSymV_set, hVvE, hEvE, hIv0, evalSymS_getD_map]
            | _ => simp only [hG] at hOk; cases hOk
          | _ => simp only [hG] at hOk; cases hOk
  | shuffleVec v1 v2 maskId =>
    simp only [hop] at hOk ⊢
    cases h1 : symAirLookup? symSt.vals v1 with
    | none => simp [h1] at hOk
    | some a =>
      cases h2 : symAirLookup? symSt.vals v2 with
      | none => simp [h1, h2] at hOk
      | some b =>
        cases hM : symAirLookup? symSt.vals maskId with
        | none => simp [h1, h2, hM] at hOk
        | some mv =>
          simp only [h1, h2, hM] at hOk ⊢
          split at hOk
          · rename_i hMaskOk
            simp only [hMaskOk, ↓reduceIte] at ⊢
            have hAW : symVWf ver a.asVec := by
              have := (hValsWf v1 a h1).1; cases a <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
            have hBW : symVWf ver b.asVec := by
              have := (hValsWf v2 b h2).1; cases b <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
            have hAE : (airSt.vals v1).asVec = evalSymV O mm env irE hist a.asVec := by
              rw [hValsEq v1 a h1]; cases a with
              | vec _ | agg _ => rfl
              | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
            have hBE : (airSt.vals v2).asVec = evalSymV O mm env irE hist b.asVec := by
              rw [hValsEq v2 b h2]; cases b with
              | vec _ | agg _ => rfl
              | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
            have hME : (airSt.vals maskId).asVec = evalSymV O mm env irE hist mv.asVec := by
              rw [hValsEq maskId mv hM]; cases mv with
              | vec _ | agg _ => rfl
              | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
            apply hBind (.vec (mv.asVec.map fun s => match s with
                | .leaf (.i32 w) => (a.asVec ++ b.asVec).getD w.toNat sUndef | _ => sUndef)) _ _ trivial _
            · intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨t, _, rfl⟩
              split
              · apply symSWf_getD; intro u hu
                rcases List.mem_append.mp hu with h | h <;> first | exact hAW u h | exact hBW u h
              · trivial
            · simp only [evalSymVal, hAE, hBE, hME, evalSymV, List.map_map, Function.comp_def]
              congr 1; apply List.map_congr_left; intro t ht
              have hT := List.all_eq_true.mp hMaskOk t ht
              cases t with
              | leaf l =>
                cases l with
                | i32 w =>
                  have hAp : evalSymV O mm env irE hist (a.asVec ++ b.asVec) =
                      evalSymV O mm env irE hist a.asVec ++ evalSymV O mm env irE hist b.asVec := by
                    simp [evalSymV, List.map_append]
                  dsimp only [evalSymS, evalSymLeaf]
                  rw [← evalSymS_getD_map, hAp]
                  simp only [evalSymV]
                | undef => rfl
                | _ => simp at hT
              | _ => simp at hT
          · cases hOk
  | extractVal aggId fIdx =>
    simp only [hop] at hOk ⊢
    cases hA : symAirLookup? symSt.vals aggId with
    | none => simp [hA] at hOk
    | some av =>
      simp only [hA] at hOk ⊢
      have hAW : symVWf ver (av.asAgg.getD fIdx []) := by
        have := (hValsWf aggId av hA).1
        cases av with
        | agg fs =>
          dsimp only [SymVal.asAgg]
          rcases getD_mem_or_default fs fIdx [] with h | h
          · rw [h]; intro _ hm; cases hm
          · exact this _ h
        | _ => intro _ hm; simp [SymVal.asAgg, List.getD] at hm
      apply hBind (.vec (av.asAgg.getD fIdx [])) _ hAW trivial _
      simp only [evalSymVal, hValsEq aggId av hA]
      congr 1
      cases av with
      | agg fs =>
        simp only [AirVal.asAgg, SymVal.asAgg, List.getD, List.getElem?_map]
        cases fs[fIdx]? <;> rfl
      | vec _ => simp [AirVal.asAgg, SymVal.asAgg, List.getD, evalSymV]
      | ptr p =>
        simp only [SymVal.asAgg, List.getD, evalSymV]
        cases evalSymPtr O mm env irE hist p <;> rfl
  | insertVal aggId elemId fIdx =>
    simp only [hop] at hOk ⊢
    cases hA : symAirLookup? symSt.vals aggId with
    | none => simp [hA] at hOk
    | some av =>
      cases hE : symAirLookup? symSt.vals elemId with
      | none => simp [hA, hE] at hOk
      | some ev =>
        simp only [hA, hE] at hOk ⊢
        have hFsW : ∀ f ∈ (match av with | .agg l => l | _ => []), symVWf ver f := by
          have := (hValsWf aggId av hA).1
          cases av with | agg l => exact this | vec _ | ptr _ => intro _ h; cases h
        have hEvW : symVWf ver ev.asVec := by
          have := (hValsWf elemId ev hE).1; cases ev <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
        have hEvE : (airSt.vals elemId).asVec = evalSymV O mm env irE hist ev.asVec := by
          rw [hValsEq elemId ev hE]; cases ev with
          | vec _ | agg _ => rfl
          | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
        let fs := match av with | .agg l => l | _ => []
        apply hBind (.agg (setSymAggField fs fIdx ev.asVec)) _ _ trivial _
        · intro f hf; unfold setSymAggField at hf
          rcases List.mem_or_eq_of_mem_set hf with h | rfl
          · split at h
            · exact hFsW f h
            · rcases List.mem_append.mp h with h1 | h2
              · exact hFsW f h1
              · rw [(List.mem_replicate.mp h2).2]; intro _ hm; cases hm
          · exact hEvW
        · rw [hValsEq aggId av hA, hEvE]
          cases av with
          | agg fs' =>
            simp only [evalSymVal, fs]
            congr 1
            unfold setSymAggField setAggField
            by_cases hlt : fIdx < fs'.length
            · have hltM : fIdx < (fs'.map (evalSymV O mm env irE (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2)).length := by
                simpa using hlt
              simp only [hlt, hltM, ↓reduceIte, List.map_set]; rfl
            · have hltM : ¬(fIdx < (fs'.map (evalSymV O mm env irE (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2)).length) := by
                simpa using hlt
              simp only [hlt, ↓reduceIte, List.map_set, List.map_append, List.map_replicate, List.length_map]; rfl
          | vec _ =>
            simp only [evalSymVal, fs]
            congr 1
            unfold setSymAggField setAggField
            simp only [List.length_nil, Nat.not_lt_zero, ↓reduceIte, List.map_set, List.map_replicate, List.nil_append]
            rfl
          | ptr p =>
            simp only [evalSymVal, fs]
            cases evalSymPtr O mm env irE (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2 p <;>
              (congr 1; unfold setSymAggField setAggField; simp only [List.length_nil, Nat.not_lt_zero, ↓reduceIte, List.map_set, List.map_replicate, List.nil_append]; rfl)
  | cmp2 lhs rhs predCode =>
    simp only [hop] at hOk ⊢
    cases h1 : symAirLookup? symSt.vals lhs with
    | none => simp [h1] at hOk
    | some lv =>
      cases h2 : symAirLookup? symSt.vals rhs with
      | none => simp [h1, h2] at hOk
      | some rv =>
        simp only [h1, h2] at hOk ⊢
        have hLW : symVWf ver lv.asVec := by
          have := (hValsWf lhs lv h1).1; cases lv <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
        have hRW : symVWf ver rv.asVec := by
          have := (hValsWf rhs rv h2).1; cases rv <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
        have hLE : (airSt.vals lhs).asVec = evalSymV O mm env irE hist lv.asVec := by
          rw [hValsEq lhs lv h1]; cases lv with
          | vec _ | agg _ => rfl
          | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
        have hRE : (airSt.vals rhs).asVec = evalSymV O mm env irE hist rv.asVec := by
          rw [hValsEq rhs rv h2]; cases rv with
          | vec _ | agg _ => rfl
          | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
        let res := List.zipWith (symAirCmp2Lane inTy varTy predCode) lv.asVec rv.asVec
        by_cases hAll : res.all Option.isSome = true
        · dsimp only [res] at hAll
          simp only [hAll, ↓reduceIte] at hOk ⊢
          apply hBind (.vec (res.map (fun o => o.getD sUndef))) _ _ trivial _
          · intro s hs; simp only [List.mem_map] at hs; rcases hs with ⟨o, ho, rfl⟩
            have hSome := List.all_eq_true.mp hAll o ho
            cases o with
            | none => simp at hSome
            | some r =>
              rcases mem_zipWith_of_mem ho with ⟨a, ha, b, hb, hr⟩
              have haw := hLW a ha; have hbw := hRW b hb
              unfold symAirCmp2Lane at hr
              by_cases hU : a = sUndef ∨ b = sUndef
              · simp only [hU, ↓reduceIte, Option.some.injEq] at hr; subst hr; trivial
              · simp only [hU, ↓reduceIte] at hr
                cases hFp : FcmpPred.ofCode? predCode with
                | some fp =>
                  simp only [hFp] at hr
                  split at hr
                  · simp only [Option.some.injEq] at hr; subst hr; exact ⟨haw, hbw⟩
                  · split at hr
                    · simp only [Option.some.injEq] at hr; subst hr; exact ⟨haw, hbw⟩
                    · cases hr
                | none =>
                  simp only [hFp] at hr
                  cases hIp : IcmpPred.ofCode? predCode with
                  | some ip =>
                    simp only [hIp, Option.some.injEq] at hr; subst hr
                    exact symSWf_symIcmp haw hbw
                  | none => simp [hIp] at hr
          · simp only [evalSymVal, hLE, hRE]
            congr 1
            have hAux : ∀ (xs ys : SymV),
                (List.zipWith (symAirCmp2Lane inTy varTy predCode) xs ys).all Option.isSome = true →
                evalSymV O mm env irE hist ((List.zipWith (symAirCmp2Lane inTy varTy predCode) xs ys).map (fun o => o.getD sUndef)) =
                List.zipWith (evalAirCmp2 O predCode)
                  (evalSymV O mm env irE hist xs) (evalSymV O mm env irE hist ys) := by
              intro xs; induction xs with
              | nil => intro _ _; rfl
              | cons x xr ih =>
                intro ys hA; cases ys with
                | nil => rfl
                | cons y yr =>
                  simp only [List.zipWith_cons_cons, List.all_cons, Bool.and_eq_true] at hA
                  simp only [List.zipWith_cons_cons, List.map_cons, evalSymV]
                  cases ho : symAirCmp2Lane inTy varTy predCode x y with
                  | none => rw [ho] at hA; cases hA.1
                  | some r =>
                    simp only [Option.getD_some]
                    rw [evalSymS_symAirCmp2Lane O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy predCode x y r ho]
                    exact congrArg (List.cons _) (ih yr hA.2)
            exact hAux lv.asVec rv.asVec hAll
        · dsimp only [res] at hAll
          simp only [hAll, Bool.false_eq_true, ↓reduceIte] at hOk
  | vselect tv fv cv =>
    simp only [hop] at hOk ⊢
    cases hT : symAirLookup? symSt.vals tv with
    | none => simp [hT] at hOk
    | some tvVal =>
      cases hF : symAirLookup? symSt.vals fv with
      | none => simp [hT, hF] at hOk
      | some fvVal =>
        cases hC : symAirLookup? symSt.vals cv with
        | none => simp [hT, hF, hC] at hOk
        | some cvVal =>
          simp only [hT, hF, hC] at hOk ⊢
          have hTE := hValsEq tv tvVal hT
          have hFE := hValsEq fv fvVal hF
          have hCE : (airSt.vals cv).asVec = evalSymV O mm env irE hist cvVal.asVec := by
            rw [hValsEq cv cvVal hC]; cases cvVal with
            | vec _ | agg _ => rfl
            | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
          have hCW : symVWf ver cvVal.asVec := by
            have := (hValsWf cv cvVal hC).1; cases cvVal <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
          by_cases h1 : (cvVal.asVec.length == 1) = true
          · simp only [h1, ↓reduceIte] at hOk ⊢
            have hCL1 : ((airSt.vals cv).asVec.length == 1) = true := by rw [hCE, evalSymV_length]; exact h1
            simp only [hCL1, ↓reduceIte]
            generalize hTv : tvVal = t0 at hOk ⊢
            generalize hFv : fvVal = f0 at hOk ⊢
            split at hOk
            · rename_i k
              subst hTv; subst hFv
              cases hCond : cvVal.asVec.getD 0 sUndef with
              | bin bop bE ekS =>
                cases bop with
                | icmp ip =>
                  cases ip with
                  | eq =>
                    cases ekS with
                    | leaf ekl =>
                      cases ekl with
                      | i32 ek =>
                        have hCond' : cvVal.asVec[0]?.getD sUndef = .bin (.icmp .eq) bE (.leaf (.i32 ek)) := by
                          simpa only [List.getD] using hCond
                        simp only [hCond] at hOk ⊢
                        by_cases hK : (k == 1 && ek.toNat == 1) = true
                        · simp only [hK, ↓reduceIte] at hOk ⊢
                          have hk1 : k = 1 := eq_of_beq (Bool.and_eq_true _ _ |>.mp hK).1
                          have hek1 : ek.toNat = 1 := eq_of_beq (Bool.and_eq_true _ _ |>.mp hK).2
                          subst hk1
                          have hBW : symSWf ver bE := by
                            have := symSWf_getD hCW 0
                            rw [hCond] at this
                            exact this.1
                          rw [hTE, hFE, hCE, evalSymS_getD_map, hCond]
                          simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymVal, evalSymPtr]
                          cases hb : evalSymS O mm env irE hist bE with
                          | vI32 bi =>
                            simp only [evalIcmp]
                            by_cases hbi1 : bi = 1
                            · subst hbi1
                              simp only [show (1 : UInt32) == ek from (beq_iff_eq.mpr (UInt32.toNat_inj.mp hek1.symm))]
                              exact hBind (.ptr (.constBankChain bE 2)) (.ptr (.constBank 1 0 false)) hBW trivial (by
                                simp [evalSymVal, evalSymPtr, hb, show (1 : Nat) < 2 by omega])
                            · have hne : (bi == ek) = false := by
                                apply beq_false_of_ne; intro he; subst he; exact hbi1 (UInt32.toNat_inj.mp hek1)
                              simp only [hne]
                              exact hBind (.ptr (.constBankChain bE 2)) (.ptr (.constBank 0 0 false)) hBW trivial (by
                                simp only [evalSymVal, evalSymPtr, hb]
                                by_cases hlt : bi.toNat < 2
                                · have h0 : bi.toNat = 0 := by
                                    have hne1 : bi.toNat ≠ 1 := fun h => hbi1 (UInt32.toNat_inj.mp h)
                                    omega
                                  simp [h0]
                                · simp [hlt])
                          | vBool _ | vF32 _ | vF16 _ | vUndef =>
                            exact hBind (.ptr (.constBankChain bE 2)) (.vec []) hBW trivial (by
                              simp [evalSymVal, evalSymPtr, hb])
                        · simp only [hK, Bool.false_eq_true, ↓reduceIte] at hOk
                      | _ => simp only [List.getD] at hCond; simp [hCond] at hOk
                    | _ => simp only [List.getD] at hCond; simp [hCond] at hOk
                  | _ => simp only [List.getD] at hCond; simp [hCond] at hOk
                | _ => simp only [List.getD] at hCond; simp [hCond] at hOk
              | _ => simp only [List.getD] at hCond; simp [hCond] at hOk
            · rename_i k bE nextBank
              subst hTv; subst hFv
              cases hCond : cvVal.asVec.getD 0 sUndef with
              | bin bop b2 ekS =>
                cases bop with
                | icmp ip =>
                  cases ip with
                  | eq =>
                    cases ekS with
                    | leaf ekl =>
                      cases ekl with
                      | i32 ek =>
                        have hCond' : cvVal.asVec[0]?.getD sUndef = .bin (.icmp .eq) b2 (.leaf (.i32 ek)) := by
                          simpa only [List.getD] using hCond
                        simp only [hCond] at hOk ⊢
                        by_cases hK : (decide (b2 = bE) && (k == nextBank) && (ek.toNat == k)) = true
                        · simp only [hK, ↓reduceIte] at hOk ⊢
                          simp only [Bool.and_eq_true, decide_eq_true_eq, beq_iff_eq] at hK
                          rcases hK with ⟨⟨hbEq, hkEq⟩, hekEq⟩
                          subst hbEq; subst hkEq
                          have hekN : ek.toNat = k := hekEq
                          have hBW : symSWf ver b2 := (hValsWf fv (.ptr (.constBankChain b2 k)) hF).1
                          rw [hTE, hFE, hCE, evalSymS_getD_map, hCond]
                          simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymVal, evalSymPtr]
                          cases hb : evalSymS O mm env irE hist b2 with
                          | vI32 bi =>
                            simp only [evalIcmp]
                            by_cases hbiK : bi = ek
                            · subst hbiK
                              simp only [beq_self_eq_true]
                              exact hBind (.ptr (.constBankChain b2 (k + 1))) (.ptr (.constBank k 0 false)) hBW trivial (by
                                simp [evalSymVal, evalSymPtr, hb, hekN])
                            · have hne : (bi == ek) = false := beq_false_of_ne hbiK
                              have hneNat : bi.toNat ≠ k := fun h => hbiK (UInt32.toNat_inj.mp (by rw [h, hekN]))
                              simp only [hne]
                              by_cases hlt : bi.toNat < k
                              · have hlt1 : bi.toNat < k + 1 := by omega
                                simp only [hlt, ↓reduceIte]
                                exact hBind (.ptr (.constBankChain b2 (k + 1))) (.ptr (.constBank bi.toNat 0 false)) hBW trivial (by
                                  simp [evalSymVal, evalSymPtr, hb, hlt1])
                              · have hlt1 : ¬(bi.toNat < k + 1) := by omega
                                simp only [hlt, ↓reduceIte]
                                exact hBind (.ptr (.constBankChain b2 (k + 1))) (.ptr (.constBank 0 0 false)) hBW trivial (by
                                  simp [evalSymVal, evalSymPtr, hb, hlt1])
                          | vBool _ | vF32 _ | vF16 _ | vUndef =>
                            exact hBind (.ptr (.constBankChain b2 (k + 1))) (.vec []) hBW trivial (by
                              simp [evalSymVal, evalSymPtr, hb])
                        · simp only [hK, Bool.false_eq_true, ↓reduceIte] at hOk
                      | _ => simp only [List.getD] at hCond; simp [hCond] at hOk
                    | _ => simp only [List.getD] at hCond; simp [hCond] at hOk
                  | _ => simp only [List.getD] at hCond; simp [hCond] at hOk
                | _ => simp only [List.getD] at hCond; simp [hCond] at hOk
              | _ => simp only [List.getD] at hCond; simp [hCond] at hOk
            · rename_i t f
              subst hTv; subst hFv
              by_cases hLenEq : (t.length == f.length) = true
              · simp only [hLenEq, ↓reduceIte] at hOk ⊢
                have hTW : symVWf ver t := (hValsWf tv (.vec t) hT).1
                have hFW : symVWf ver f := (hValsWf fv (.vec f) hF).1
                have hEqL : t.length = f.length := eq_of_beq hLenEq
                let outS := (List.range t.length).map fun i =>
                  symSelectValPowVlk mm vlk (cvVal.asVec.getD 0 sUndef) (t.getD i sUndef) (f.getD i sUndef)
                have hOutW : symVWf ver outS := by
                  intro s hs; simp [outS] at hs; rcases hs with ⟨i, _, rfl⟩
                  exact symSWf_symSelectValPowVlk (symSWf_getD hCW 0) (symSWf_getD hTW i) (symSWf_getD hFW i)
                have hSelEval : ∀ c tv fv,
                    evalSymS O mm env irE hist (symSelectValPowVlk mm vlk c tv fv) =
                      match evalSymS O mm env irE hist c with
                      | .vBool true => evalSymS O mm env irE hist tv
                      | .vBool false => evalSymS O mm env irE hist fv
                      | _ => .vUndef := fun c tv fv => by
                  unfold symSelectValPowVlk
                  cases c with
                  | leaf l =>
                    cases l with
                    | bool b => cases b <;> rfl
                    | _ =>
                      rw [evalSymS_mkSelectPowVlk O hL mm env irE hist vlk hVlk]
                      change evalSymTernary O mm .select (evalSymS O mm env irE hist _) _ _ = _
                      cases evalSymS O mm env irE hist _ with | vBool b => cases b <;> rfl | _ => rfl
                  | _ =>
                    rw [evalSymS_mkSelectPowVlk O hL mm env irE hist vlk hVlk]
                    change evalSymTernary O mm .select (evalSymS O mm env irE hist _) _ _ = _
                    cases evalSymS O mm env irE hist _ with | vBool b => cases b <;> rfl | _ => rfl
                rw [hTE, hFE, hCE, evalSymS_getD_map]
                simp only [evalSymVal]
                cases hcE : evalSymS O mm env irE hist (cvVal.asVec.getD 0 sUndef) with
                | vBool b =>
                  cases b
                  · exact hBind (.vec outS) (.vec (evalSymV O mm env irE hist f)) hOutW trivial (by
                      simp only [evalSymVal, outS, evalSymV, List.map_map, Function.comp_def,
                                 hSelEval, hcE]
                      congr 1; apply List.ext_getElem
                      · simp [hEqL]
                      · intro i h1i h2i
                        have hfi : i < f.length := by simpa using h2i
                        simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem hfi, Option.getD_some])
                  · exact hBind (.vec outS) (.vec (evalSymV O mm env irE hist t)) hOutW trivial (by
                      simp only [evalSymVal, outS, evalSymV, List.map_map, Function.comp_def,
                                 hSelEval, hcE]
                      congr 1; apply List.ext_getElem
                      · simp
                      · intro i h1i h2i
                        have hti : i < t.length := by simpa using h2i
                        simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem hti, Option.getD_some])
                | vI32 _ | vF32 _ | vF16 _ | vUndef =>
                  exact hBind (.vec outS) (.vec (List.replicate (evalSymV O mm env irE hist t).length .vUndef)) hOutW trivial (by
                    simp only [evalSymVal, outS, evalSymV, List.map_map, Function.comp_def,
                               hSelEval, hcE]
                    congr 1; apply List.ext_getElem <;> simp)
              · simp [hLenEq] at hOk
            · cases hOk
          · simp only [h1, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
            have hCL1 : ((airSt.vals cv).asVec.length == 1) = false := by
              rw [hCE, evalSymV_length]; exact Bool.eq_false_iff.mpr h1
            have hTW : symVWf ver tvVal.asVec := by
              have := (hValsWf tv tvVal hT).1; cases tvVal <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
            have hFW : symVWf ver fvVal.asVec := by
              have := (hValsWf fv fvVal hF).1; cases fvVal <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
            have hTVE : (airSt.vals tv).asVec = evalSymV O mm env irE hist tvVal.asVec := by
              rw [hTE]; cases tvVal with
              | vec _ | agg _ => rfl
              | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
            have hFVE : (airSt.vals fv).asVec = evalSymV O mm env irE hist fvVal.asVec := by
              rw [hFE]; cases fvVal with
              | vec _ | agg _ => rfl
              | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
            rw [hCL1]
            apply hBind (.vec (symZipWith3 (symSelectValPowVlk mm vlk) cvVal.asVec tvVal.asVec fvVal.asVec)) _ _ trivial _
            · intro s hs
              clear hOk hTE hFE hCE hTVE hFVE hCL1
              revert hCW hTW hFW hs
              generalize cvVal.asVec = cs; generalize tvVal.asVec = ts; generalize fvVal.asVec = fs'
              induction cs generalizing ts fs' with
              | nil => intro _ _ _ hs; simp [symZipWith3] at hs
              | cons x xr ih =>
                cases ts with
                | nil => intro _ _ _ hs; simp [symZipWith3] at hs
                | cons y yr =>
                  cases fs' with
                  | nil => intro _ _ _ hs; simp [symZipWith3] at hs
                  | cons z zr =>
                    intro h1w h2w h3w hs; simp only [symZipWith3, List.mem_cons] at hs
                    rcases hs with rfl | hrest
                    · exact symSWf_symSelectValPowVlk (h1w x (List.mem_cons_self ..)) (h2w y (List.mem_cons_self ..)) (h3w z (List.mem_cons_self ..))
                    · exact ih yr zr (fun u hu => h1w u (List.mem_cons_of_mem x hu)) (fun u hu => h2w u (List.mem_cons_of_mem y hu)) (fun u hu => h3w u (List.mem_cons_of_mem z hu)) hrest
            · simp only [evalSymVal, hCE, hTVE, hFVE]
              congr 1
              exact evalSymS_zipWith_3 O mm env irE hist (symSelectValPowVlk mm vlk)
                (fun c t f => match c with | .vBool b => if b then t else f | _ => .vUndef)
                (fun c t f => by
                  unfold symSelectValPowVlk
                  cases c with
                  | leaf l =>
                    cases l with
                    | bool b => cases b <;> rfl
                    | _ =>
                      rw [evalSymS_mkSelectPowVlk O hL mm env irE hist vlk hVlk]
                      change evalSymTernary O mm .select (evalSymS O mm env irE hist _) _ _ = _
                      cases evalSymS O mm env irE hist _ with | vBool b => cases b <;> rfl | _ => rfl
                  | _ =>
                    rw [evalSymS_mkSelectPowVlk O hL mm env irE hist vlk hVlk]
                    change evalSymTernary O mm .select (evalSymS O mm env irE hist _) _ _ = _
                    cases evalSymS O mm env irE hist _ with | vBool b => cases b <;> rfl | _ => rfl)
                cvVal.asVec tvVal.asVec fvVal.asVec
  | call fnName argIds producesVal =>
    simp only [hop] at hOk ⊢
    by_cases hDisc : (fnName == "air.discard_fragment") = true
    · simp only [hDisc, ↓reduceIte]
      exact ⟨hLogWf, hLogF32, hValsWf, { airSt with discarded := true }, rfl, hValsEq, hScEq, hScLen, rfl⟩
    · have hDiscF : (fnName == "air.discard_fragment") = false := Bool.eq_false_iff.mpr hDisc
      simp only [hDiscF, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
      by_cases hAll : (argIds.map (symAirLookup? symSt.vals)).all Option.isSome = true
      · simp only [hAll, ↓reduceIte] at hOk ⊢
        let args := (argIds.map (symAirLookup? symSt.vals)).map (fun o => o.getD (.vec []))
        have hArgEq : argIds.map airSt.vals = args.map (evalSymVal O mm env irE hist) := by
          simp only [args, List.map_map, Function.comp_def]
          apply List.map_congr_left
          intro id hid
          have hSome := List.all_eq_true.mp hAll _ (List.mem_map_of_mem hid)
          cases hL' : symAirLookup? symSt.vals id with
          | none => simp [hL'] at hSome
          | some sv => exact hValsEq id sv hL'
        have hArgWf : ∀ a ∈ args, symValWf ver a := by
          intro a ha; simp only [args, List.mem_map] at ha
          rcases ha with ⟨o, ho, rfl⟩
          have hSome := List.all_eq_true.mp hAll o (List.mem_map.mpr ho)
          cases o with
          | none => simp at hSome
          | some sv =>
            rcases ho with ⟨id, _, hL'⟩
            exact (hValsWf id sv hL').1
        cases hCall : symAirCall mm vlk fnName args with
        | none => simp only [args] at hCall; simp only [hCall] at hOk; cases hOk
        | some optRes =>
          cases optRes with
          | none => exact False.elim (symAirCall_not_some_none hDiscF hCall)
          | some res =>
            simp only at hOk ⊢
            rw [hArgEq, evalSymVal_symAirCall O hL mm env cfg irE hist vlk hVlk hEnv fnName args res hCall]
            have hResWf : symValWf ver res := symValWf_symAirCall hArgWf hCall
            have hResBank : symValBankOk mm isVs maxConstIdx res := symValBankOk_symAirCall hCall
            cases producesVal
            · simp only [Bool.false_eq_true, ↓reduceIte]
              refine ⟨hLogWf, hLogF32, hValsWf, ?_⟩
              simp only [hMiss]
              exact ⟨airSt, rfl, hValsEq, hScEq, hScLen, hDiscEq⟩
            · exact hBind res (evalSymVal O mm env irE hist res) hResWf hResBank rfl
      · simp [hAll] at hOk
  | load ptrId isScalar scalarTag =>
    simp only [hop] at hOk ⊢
    cases hP : symAirLookup? symSt.vals ptrId with
    | none => simp [hP] at hOk
    | some pv =>
      simp only [hP] at hOk ⊢
      have ⟨hPw, hPb⟩ := hValsWf ptrId pv hP
      have hPe := hValsEq ptrId pv hP
      cases hPtr : pv.asPtr with
      | none => simp [hPtr] at hOk
      | some sp =>
        have hPtrW : symPtrWf ver sp := by cases pv <;> simp [SymVal.asPtr] at hPtr <;> subst hPtr <;> exact hPw
        have hPtrB : symPtrBankOk mm isVs maxConstIdx sp := by cases pv <;> simp [SymVal.asPtr] at hPtr <;> subst hPtr <;> exact hPb
        have hPtrE : (airSt.vals ptrId).asPtr = evalSymPtr O mm env irE hist sp := by
          rw [hPe]; cases pv with
          | ptr p =>
            simp only [SymVal.asPtr, Option.some.injEq] at hPtr; subst hPtr
            simp only [evalSymVal]; cases evalSymPtr O mm env irE hist p <;> rfl
          | vec _ | agg _ => simp [SymVal.asPtr] at hPtr
        cases sp with
        | scratch sid idx =>
          simp only [hPtr] at hOk ⊢
          cases isScalar
          · simp only [Bool.false_eq_true, ↓reduceIte] at hOk ⊢
            rw [hPtrE]; simp only [evalSymPtr]
            cases hI : evalSymS O mm env irE hist idx with
            | vI32 i =>
              exact hBind (.vec ((List.range 4).map fun c => .scratchLoad sid ver idx c))
                (.vec (airSt.scratches sid i.toNat))
                (by intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; exact ⟨Nat.le_refl ver, hPtrW⟩) trivial (by
                  rw [show List.range 4 = [0, 1, 2, 3] by decide]
                  simp only [evalSymVal, evalSymV, List.map_cons, List.map_nil, evalSymS, hI]
                  have hScI := hScEq sid i.toNat
                  dsimp only [hist, ver]
                  rw [← hScI]
                  exact congrArg AirVal.vec (vec4_eta (hScLen sid i.toNat)))
            | vBool _ | vF32 _ | vF16 _ | vUndef =>
              exact hBind (.vec ((List.range 4).map fun c => .scratchLoad sid ver idx c))
                (.vec [.vUndef, .vUndef, .vUndef, .vUndef])
                (by intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; exact ⟨Nat.le_refl ver, hPtrW⟩) trivial (by
                  rw [show List.range 4 = [0, 1, 2, 3] by decide]
                  simp only [evalSymVal, evalSymV, List.map_cons, List.map_nil, evalSymS, hI])
          · simp at hOk
        | constBuf off isSc =>
          simp only [hPtr] at hOk ⊢
          by_cases hSc : (isSc || isScalar) = true
          · simp only [hSc, ↓reduceIte] at hOk ⊢
            cases off with
            | leaf l =>
              cases l with
              | i32 w =>
                rw [hPtrE]; simp only [evalSymPtr, evalSymS, evalSymLeaf, hSc, ↓reduceIte]
                exact hBind (.vec [.constFloat (sI32 (UInt32.ofNat (w.toNat / 4))) (w.toNat % 4)])
                  (.vec [(env.constFloat (w.toNat / 4)).getD (w.toNat % 4) .vUndef])
                  (by intro s hs; simp at hs; subst hs; trivial) trivial (by
                    simp only [evalSymVal, evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf]
                    have hlt : w.toNat / 4 < 4294967296 := by have := UInt32.toNat_lt w; omega
                    rw [UInt32.toNat_ofNat', Nat.mod_eq_of_lt hlt])
              | _ => simp at hOk
            | _ => simp at hOk
          · simp only [hSc, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
            have hIsScF : isScalar = false := by cases isScalar <;> simp_all
            rw [hPtrE]; simp only [evalSymPtr]
            cases hOff : evalSymS O mm env irE hist off with
            | vI32 i =>
              simp only [hSc, Bool.false_eq_true, ↓reduceIte]
              exact hBind (.vec ((List.range 4).map fun c => .constFloat off c))
                (.vec (env.constFloat i.toNat))
                (by intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; exact hPtrW) trivial (by
                  simp only [evalSymVal, evalSymV, List.map_map, Function.comp_def, evalSymS, hOff]
                  congr 1; apply List.ext_getElem
                  · simp [hCfLen i.toNat]
                  · intro k h1k h2k
                    simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2k, Option.getD_some])
            | vBool _ | vF32 _ | vF16 _ | vUndef =>
              simp only [hIsScF, Bool.false_eq_true, ↓reduceIte]
              exact hBind (.vec ((List.range 4).map fun c => .constFloat off c))
                (.vec [.vUndef, .vUndef, .vUndef, .vUndef])
                (by intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; exact hPtrW) trivial (by
                  rw [show List.range 4 = [0, 1, 2, 3] by decide]
                  simp only [evalSymVal, evalSymV, List.map_cons, List.map_nil, evalSymS, hOff])
        | constBank bi off isSc =>
          simp only [hPtr] at hOk ⊢
          by_cases hSc : (isSc || isScalar) = true
          · simp only [hSc, ↓reduceIte] at hOk ⊢
            cases off with
            | leaf l =>
              cases l with
              | i32 w =>
                let reg := (directBankBaseReg isVs (UInt32.ofNat bi)).toNat + w.toNat / 4
                by_cases hLt : reg < 4294967296
                · dsimp only [reg] at hLt
                  simp only [hLt, ↓reduceIte] at hOk ⊢
                  rw [hPtrE]; simp only [evalSymPtr, evalSymS, evalSymLeaf, hSc, ↓reduceIte]
                  exact hBind (.vec [.constFloat (sI32 (UInt32.ofNat reg)) (w.toNat % 4)])
                    (.vec [(env.constFloat reg).getD (w.toNat % 4) .vUndef])
                    (by intro s hs; simp at hs; subst hs; trivial) trivial (by
                      have hLt' : reg < 2 ^ 32 := by change reg < 4294967296; exact hLt
                      simp only [evalSymVal, evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf,
                                 UInt32.toNat_ofNat', Nat.mod_eq_of_lt hLt'])
                · dsimp only [reg] at hLt
                  simp only [hLt, ↓reduceIte] at hOk; cases hOk
              | _ => simp at hOk
            | _ => simp at hOk
          · simp only [hSc, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
            cases off with
            | leaf l =>
              cases l with
              | i32 w =>
                let reg := (directBankBaseReg isVs (UInt32.ofNat bi)).toNat + w.toNat
                by_cases hLt : reg < 4294967296
                · dsimp only [reg] at hLt
                  simp only [hLt, ↓reduceIte] at hOk ⊢
                  rw [hPtrE]; simp only [evalSymPtr, evalSymS, evalSymLeaf, hSc, Bool.false_eq_true, ↓reduceIte]
                  exact hBind (.vec ((List.range 4).map fun c => .constFloat (sI32 (UInt32.ofNat reg)) c))
                    (.vec (env.constFloat reg))
                    (by intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; trivial) trivial (by
                      have hLt' : reg < 2 ^ 32 := by change reg < 4294967296; exact hLt
                      simp only [evalSymVal, evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf,
                                 UInt32.toNat_ofNat', Nat.mod_eq_of_lt hLt']
                      congr 1; apply List.ext_getElem
                      · simp [hCfLen _]
                      · intro k h1k h2k
                        simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2k, Option.getD_some])
                · dsimp only [reg] at hLt
                  simp only [hLt, ↓reduceIte] at hOk; cases hOk
              | _ => simp at hOk
            | _ => simp at hOk
        | constBankDyn idxExpr localExpr bankExpr =>
          simp only [hPtr] at hOk ⊢
          cases isScalar
          · simp only [Bool.false_eq_true, ↓reduceIte] at hOk ⊢
            rw [hPtrE]; simp only [evalSymPtr]
            rcases hPtrB with ⟨hMc, hCert, hBForm⟩
            have hOutW : symVWf ver ((List.range 4).map fun c => .constFloat idxExpr c) :=
              fun s hs => by simp at hs; rcases hs with ⟨_, _, rfl⟩; exact hPtrW.1
            cases hIdx : evalSymS O mm env irE hist idxExpr with
            | vI32 w =>
              have hWle := certI32Le_sound O mm env irE hist (if isVs then 255 else maxConstIdx) idxExpr w hCert hIdx
              cases isVs
              · simp only [Bool.false_eq_true, ↓reduceIte] at hBForm hWle
                rcases hBForm with ⟨rfl, rfl⟩
                have hW256 : w.toNat < 256 := by omega
                have ⟨hB, hL', hSum⟩ := evalSymS_psDirectBank_roundtrip O mm env irE hist idxExpr w hIdx hW256
                have hB' : evalSymS O mm env irE hist (.bin (.ibin .lshr) idxExpr (.leaf (.i32 5))) = .vI32 (w >>> 5) := by
                  unfold symBankExpr at hB
                  simp only [Bool.false_eq_true, ↓reduceIte, evalSymS_symIbin] at hB
                  exact hB
                simp only [hB', hL', Bool.false_or, Bool.false_eq_true, ↓reduceIte, directBankBaseReg, UInt32.ofNat_toNat]
                rw [hSum]
                exact hBind (.vec ((List.range 4).map fun c => .constFloat idxExpr c))
                  (.vec (env.constFloat w.toNat)) hOutW trivial (by
                    simp only [evalSymVal, evalSymV, List.map_map, Function.comp_def, evalSymS, hIdx]
                    congr 1; apply List.ext_getElem
                    · simp [hCfLen w.toNat]
                    · intro k h1k h2k
                      simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2k, Option.getD_some])
              · simp only [↓reduceIte] at hBForm hWle
                rcases hBForm with ⟨rfl, rfl⟩
                have hW256 : w.toNat < 256 := by omega
                have ⟨hB, hL', hSum, _⟩ := evalSymS_vsDirectBank_roundtrip O mm env irE hist idxExpr w hIdx hW256
                have hB' : evalSymS O mm env irE hist
                    (.tri .select (.bin (.icmp .ult) idxExpr (.leaf (.i32 32)))
                      (.bin (.ibin .lshr) idxExpr (.leaf (.i32 3)))
                      (.bin (.ibin .add) (.bin (.ibin .lshr) idxExpr (.leaf (.i32 5))) (.leaf (.i32 3)))) =
                    .vI32 (vsDirectBankForReg w) := by
                  unfold symBankExpr vsDirectBankForReg at hB
                  simp only [↓reduceIte, evalSymS_symSelectVal, evalSymS_symIcmp, evalSymS_symIbin,
                             hIdx, evalSymS, evalSymLeaf, evalSymBinary, evalIntBinOp] at hB ⊢
                  exact hB
                simp only [hB', hL', Bool.false_or, Bool.false_eq_true, ↓reduceIte, directBankBaseReg, UInt32.ofNat_toNat]
                rw [hSum]
                exact hBind (.vec ((List.range 4).map fun c => .constFloat idxExpr c))
                  (.vec (env.constFloat w.toNat)) hOutW trivial (by
                    simp only [evalSymVal, evalSymV, List.map_map, Function.comp_def, evalSymS, hIdx]
                    congr 1; apply List.ext_getElem
                    · simp [hCfLen w.toNat]
                    · intro k h1k h2k
                      simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2k, Option.getD_some])
            | vBool _ | vF32 _ | vF16 _ | vUndef =>
              cases isVs
              · simp only [Bool.false_eq_true, ↓reduceIte] at hBForm; rcases hBForm with ⟨rfl, rfl⟩
                simp only [evalSymS, hIdx, evalSymBinary]
                exact hBind (.vec ((List.range 4).map fun c => .constFloat idxExpr c))
                  (.vec [.vUndef, .vUndef, .vUndef, .vUndef]) hOutW trivial (by
                    rw [show List.range 4 = [0, 1, 2, 3] by decide]
                    simp only [evalSymVal, evalSymV, List.map_cons, List.map_nil, evalSymS, hIdx])
              · simp only [↓reduceIte] at hBForm; rcases hBForm with ⟨rfl, rfl⟩
                simp only [evalSymS, hIdx, evalSymBinary, evalSymTernary]
                exact hBind (.vec ((List.range 4).map fun c => .constFloat idxExpr c))
                  (.vec [.vUndef, .vUndef, .vUndef, .vUndef]) hOutW trivial (by
                    rw [show List.range 4 = [0, 1, 2, 3] by decide]
                    simp only [evalSymVal, evalSymV, List.map_cons, List.map_nil, evalSymS, hIdx])
          · simp at hOk
        | runtimeUniform src f4Idx =>
          simp only [hPtr] at hOk ⊢
          rw [hPtrE]; simp only [evalSymPtr]
          exact hBind (.vec ((List.range 4).map fun c => .leaf (.runtimeUniform src f4Idx c)))
            (.vec (env.runtimeUniform src f4Idx))
            (by intro s hs; simp at hs; rcases hs with ⟨_, _, rfl⟩; trivial) trivial (by
              simp only [evalSymVal, evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf]
              congr 1; apply List.ext_getElem
              · simp [hRuLen src f4Idx]
              · intro k h1k h2k
                simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2k, Option.getD_some])
        | funcConst fcId =>
          simp only [hPtr] at hOk ⊢
          rw [hPtrE]; simp only [evalSymPtr]
          exact hBind (.vec [.leaf (.funcConst fcId)]) (.vec [.vI32 (env.funcConst fcId)])
            (by intro s hs; simp at hs; subst hs; trivial) trivial rfl
        | rawStream s byteOff =>
          simp only [hPtr] at hOk ⊢
          cases isScalar
          · simp at hOk
          · simp only [↓reduceIte] at hOk ⊢
            rw [hPtrE]; simp only [evalSymPtr]
            cases hOff : evalSymS O mm env irE hist byteOff with
            | vI32 off =>
              exact hBind (.vec [.rawStreamLoad s byteOff scalarTag])
                (.vec [env.vertexStreamLoad s off scalarTag])
                (by intro t ht; simp at ht; subst ht; exact hPtrW) trivial (by
                  simp [evalSymVal, evalSymV, evalSymS, hOff])
            | vBool _ | vF32 _ | vF16 _ | vUndef =>
              exact hBind (.vec [.rawStreamLoad s byteOff scalarTag])
                (.vec [.vUndef])
                (by intro t ht; simp at ht; subst ht; exact hPtrW) trivial (by
                  simp [evalSymVal, evalSymV, evalSymS, hOff])
        | constBankChain _ _ | texture _ _ _ _ _ | sampler _ => simp [hPtr] at hOk
  | gep basePtr idxVal _ _ =>
    simp only [hop] at hOk ⊢
    cases hB : symAirLookup? symSt.vals basePtr with
    | none => simp [hB] at hOk
    | some bp =>
      cases hI : symAirLookup? symSt.vals idxVal with
      | none => simp [hB, hI] at hOk
      | some iv =>
        simp only [hB, hI] at hOk ⊢
        have ⟨hBw, _⟩ := hValsWf basePtr bp hB
        have hIW : symVWf ver iv.asVec := by
          have := (hValsWf idxVal iv hI).1; cases iv <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
        have hOffW : symSWf ver (iv.asVec.getD 0 sUndef) := symSWf_getD hIW 0
        have hOffE : (airSt.vals idxVal).asVec.getD 0 .vUndef = evalSymS O mm env irE hist (iv.asVec.getD 0 sUndef) := by
          have hIE : (airSt.vals idxVal).asVec = evalSymV O mm env irE hist iv.asVec := by
            rw [hValsEq idxVal iv hI]; cases iv with
            | vec _ | agg _ => rfl
            | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
          rw [hIE, evalSymS_getD_map]
        cases hPtr : bp.asPtr with
        | none => simp [hPtr] at hOk
        | some sp =>
          have hPtrW : symPtrWf ver sp := by cases bp <;> simp [SymVal.asPtr] at hPtr <;> subst hPtr <;> exact hBw
          have hPtrE : (airSt.vals basePtr).asPtr = evalSymPtr O mm env irE hist sp := by
            rw [hValsEq basePtr bp hB]; cases bp with
            | ptr p =>
              simp only [SymVal.asPtr, Option.some.injEq] at hPtr; subst hPtr
              simp only [evalSymVal]; cases evalSymPtr O mm env irE hist p <;> rfl
            | vec _ | agg _ => simp [SymVal.asPtr] at hPtr
          rw [hOffE, hPtrE]
          cases sp with
          | scratch sid base =>
            cases base with
            | leaf l =>
              cases l with
              | i32 _ =>
                simp only [hPtr] at hOk ⊢
                simp only [evalSymPtr, evalSymS, evalSymLeaf]
                cases hO : evalSymS O mm env irE hist (iv.asVec.getD 0 sUndef) with
                | vI32 off =>
                  exact hBind (.ptr (.scratch sid (iv.asVec.getD 0 sUndef))) (.ptr (.scratch sid off.toNat false))
                    hOffW trivial (by simp only [evalSymVal, evalSymPtr, List.getD] at hO ⊢; rw [hO])
                | vBool _ | vF32 _ | vF16 _ | vUndef =>
                  exact hBind (.ptr (.scratch sid (iv.asVec.getD 0 sUndef))) (.vec [])
                    hOffW trivial (by simp only [evalSymVal, evalSymPtr, List.getD] at hO ⊢; rw [hO])
              | _ => simp [hPtr] at hOk
            | _ => simp [hPtr] at hOk
          | constBuf base isSc =>
            simp only [hPtr] at hOk ⊢
            simp only [evalSymPtr]
            cases hBase : evalSymS O mm env irE hist base with
            | vI32 bw =>
              cases hO : evalSymS O mm env irE hist (iv.asVec.getD 0 sUndef) with
              | vI32 off =>
                exact hBind (.ptr (.constBuf (symAddOffset base (iv.asVec.getD 0 sUndef)) isSc))
                  (.ptr (.constBuf (bw + off) isSc)) (symSWf_symAddOffset hPtrW hOffW) trivial
                  (by
                    simp only [evalSymVal, evalSymPtr]
                    rw [evalSymS_symAddOffset_match O mm env irE hist base (iv.asVec.getD 0 sUndef)
                          (fun w => some (AirPtr.constBuf w isSc)) none, hBase, hO])
              | vBool _ | vF32 _ | vF16 _ | vUndef =>
                exact hBind (.ptr (.constBuf (symAddOffset base (iv.asVec.getD 0 sUndef)) isSc))
                  (.vec []) (symSWf_symAddOffset hPtrW hOffW) trivial
                  (by
                    simp only [evalSymVal, evalSymPtr]
                    rw [evalSymS_symAddOffset_match O mm env irE hist base (iv.asVec.getD 0 sUndef)
                          (fun w => some (AirPtr.constBuf w isSc)) none, hBase, hO])
            | vBool _ | vF32 _ | vF16 _ | vUndef =>
              cases evalSymS O mm env irE hist (iv.asVec.getD 0 sUndef) <;>
                exact hBind (.ptr (.constBuf (symAddOffset base (iv.asVec.getD 0 sUndef)) isSc))
                  (.vec []) (symSWf_symAddOffset hPtrW hOffW) trivial
                  (by
                    simp only [evalSymVal, evalSymPtr]
                    rw [evalSymS_symAddOffset_match O mm env irE hist base (iv.asVec.getD 0 sUndef)
                          (fun w => some (AirPtr.constBuf w isSc)) none, hBase])
          | constBank bi base isSc =>
            simp only [hPtr] at hOk ⊢
            simp only [evalSymPtr]
            cases hBase : evalSymS O mm env irE hist base with
            | vI32 bw =>
              cases hO : evalSymS O mm env irE hist (iv.asVec.getD 0 sUndef) with
              | vI32 off =>
                exact hBind (.ptr (.constBank bi (symAddOffset base (iv.asVec.getD 0 sUndef)) isSc))
                  (.ptr (.constBank bi (bw + off) isSc)) (symSWf_symAddOffset hPtrW hOffW) trivial
                  (by
                    simp only [evalSymVal, evalSymPtr]
                    rw [evalSymS_symAddOffset_match O mm env irE hist base (iv.asVec.getD 0 sUndef)
                          (fun w => some (AirPtr.constBank bi w isSc)) none, hBase, hO])
              | vBool _ | vF32 _ | vF16 _ | vUndef =>
                exact hBind (.ptr (.constBank bi (symAddOffset base (iv.asVec.getD 0 sUndef)) isSc))
                  (.vec []) (symSWf_symAddOffset hPtrW hOffW) trivial
                  (by
                    simp only [evalSymVal, evalSymPtr]
                    rw [evalSymS_symAddOffset_match O mm env irE hist base (iv.asVec.getD 0 sUndef)
                          (fun w => some (AirPtr.constBank bi w isSc)) none, hBase, hO])
            | vBool _ | vF32 _ | vF16 _ | vUndef =>
              cases evalSymS O mm env irE hist (iv.asVec.getD 0 sUndef) <;>
                exact hBind (.ptr (.constBank bi (symAddOffset base (iv.asVec.getD 0 sUndef)) isSc))
                  (.vec []) (symSWf_symAddOffset hPtrW hOffW) trivial
                  (by
                    simp only [evalSymVal, evalSymPtr]
                    rw [evalSymS_symAddOffset_match O mm env irE hist base (iv.asVec.getD 0 sUndef)
                          (fun w => some (AirPtr.constBank bi w isSc)) none, hBase])
          | rawStream s base =>
            simp only [hPtr] at hOk ⊢
            simp only [evalSymPtr]
            cases hBase : evalSymS O mm env irE hist base with
            | vI32 bw =>
              cases hO : evalSymS O mm env irE hist (iv.asVec.getD 0 sUndef) with
              | vI32 off =>
                exact hBind (.ptr (.rawStream s (symAddOffset base (iv.asVec.getD 0 sUndef))))
                  (.ptr (.rawStream s (bw + off))) (symSWf_symAddOffset hPtrW hOffW) trivial
                  (by
                    simp only [evalSymVal, evalSymPtr]
                    rw [evalSymS_symAddOffset_match O mm env irE hist base (iv.asVec.getD 0 sUndef)
                          (fun w => some (AirPtr.rawStream s w)) none, hBase, hO])
              | vBool _ | vF32 _ | vF16 _ | vUndef =>
                exact hBind (.ptr (.rawStream s (symAddOffset base (iv.asVec.getD 0 sUndef))))
                  (.vec []) (symSWf_symAddOffset hPtrW hOffW) trivial
                  (by
                    simp only [evalSymVal, evalSymPtr]
                    rw [evalSymS_symAddOffset_match O mm env irE hist base (iv.asVec.getD 0 sUndef)
                          (fun w => some (AirPtr.rawStream s w)) none, hBase, hO])
            | vBool _ | vF32 _ | vF16 _ | vUndef =>
              cases evalSymS O mm env irE hist (iv.asVec.getD 0 sUndef) <;>
                exact hBind (.ptr (.rawStream s (symAddOffset base (iv.asVec.getD 0 sUndef))))
                  (.vec []) (symSWf_symAddOffset hPtrW hOffW) trivial
                  (by
                    simp only [evalSymVal, evalSymPtr]
                    rw [evalSymS_symAddOffset_match O mm env irE hist base (iv.asVec.getD 0 sUndef)
                          (fun w => some (AirPtr.rawStream s w)) none, hBase])
          | runtimeUniform src base =>
            simp only [hPtr] at hOk ⊢
            cases hO : iv.asVec.getD 0 sUndef with
            | leaf l =>
              cases l with
              | i32 w =>
                exact hBind (.ptr (.runtimeUniform src (base + w.toNat))) (.ptr (.runtimeUniform src (base + w.toNat)))
                  trivial trivial rfl
              | _ => simp only [List.getD] at hO; simp [hO] at hOk
            | _ => simp only [List.getD] at hO; simp [hO] at hOk
          | constBankDyn _ _ _ => simp [hPtr] at hOk
          | funcConst fcId =>
            simp only [hPtr] at hOk ⊢
            simp only [evalSymPtr]
            cases evalSymS O mm env irE hist (iv.asVec.getD 0 sUndef) <;>
              exact hBind (.ptr (.funcConst fcId)) (.ptr (.funcConst fcId)) trivial trivial rfl
          | texture sid d sh hf tt =>
            simp only [hPtr] at hOk ⊢
            simp only [evalSymPtr]
            cases evalSymS O mm env irE hist (iv.asVec.getD 0 sUndef) <;>
              exact hBind (.ptr (.texture sid d sh hf tt)) (.ptr (.texture sid d sh hf tt)) trivial trivial rfl
          | sampler sid =>
            simp only [hPtr] at hOk ⊢
            simp only [evalSymPtr]
            cases evalSymS O mm env irE hist (iv.asVec.getD 0 sUndef) <;>
              exact hBind (.ptr (.sampler sid)) (.ptr (.sampler sid)) trivial trivial rfl
          | constBankChain bankExpr nextBank =>
            simp only [hPtr] at hOk ⊢
            cases bankExpr with
            | tri top tc tt tf =>
              cases top <;> try simp at hOk
              cases tc with
              | bin bop idxAbs c32 =>
                cases bop <;> try simp at hOk
                rename_i ip; cases ip <;> try simp at hOk
                cases c32 with
                | leaf l32 =>
                  cases l32 <;> try simp at hOk
                  rename_i w32
                  by_cases hw32 : w32 = 32
                  · subst hw32
                    cases tt with
                    | bin tbop idxA c3 =>
                      cases tbop <;> try simp at hOk
                      rename_i ib1; cases ib1 <;> try simp at hOk
                      cases c3 with
                      | leaf l3 =>
                        cases l3 <;> try simp at hOk
                        rename_i w3
                        by_cases hw3 : w3 = 3
                        · subst hw3
                          cases tf with
                          | bin fbop sh5 c3b =>
                            cases fbop <;> try simp at hOk
                            rename_i ib2; cases ib2 <;> try simp at hOk
                            cases sh5 with
                            | bin sbop idxB c5 =>
                              cases sbop <;> try simp at hOk
                              rename_i ib3; cases ib3 <;> try simp at hOk
                              cases c5 with
                              | leaf l5 =>
                                cases l5 <;> try simp at hOk
                                rename_i w5
                                by_cases hw5 : w5 = 5
                                · subst hw5
                                  cases c3b with
                                  | leaf l3b =>
                                    cases l3b <;> try simp at hOk
                                    rename_i w3b
                                    by_cases hw3b : w3b = 3
                                    · subst hw3b
                                      generalize hDisc : SymS.tri .select (.bin (.icmp .ult) idxAbs (.leaf (.i32 32)))
                                        (.bin (.ibin .lshr) idxA (.leaf (.i32 3)))
                                        (.bin (.ibin .add) (.bin (.ibin .lshr) idxB (.leaf (.i32 5))) (.leaf (.i32 3))) = d at hOk
                                      split at hOk
                                      · cases hDisc
                                        split at hOk
                                        · rename_i hCond
                                          rcases hCond with ⟨⟨⟨⟨⟨⟨hVs, hNB⟩, hMc⟩, hCert⟩, hEqA⟩, hEqB⟩, hOff⟩
                                          subst hVs; subst hEqA; subst hEqB; subst hNB
                                          have hOffD : iv.asVec.getD 0 sUndef = symLocalExpr mm true idxAbs := by
                                            simpa only [List.getD] using hOff
                                          have hIdxW : symSWf ver idxAbs := hPtrW.1.1
                                          simp only [evalSymPtr, hOffD]
                                          cases hIdx : evalSymS O mm env irE hist idxAbs with
                                          | vI32 w =>
                                            have hW256 : w.toNat < 256 := by
                                              have := certI32Le_sound O mm env irE hist 255 idxAbs w hCert hIdx; omega
                                            have ⟨hB, hL', _, hLt11⟩ := evalSymS_vsDirectBank_roundtrip O mm env irE hist idxAbs w hIdx hW256
                                            have hB' : evalSymS O mm env irE hist
                                                (.tri .select (.bin (.icmp .ult) idxAbs (.leaf (.i32 32)))
                                                  (.bin (.ibin .lshr) idxAbs (.leaf (.i32 3)))
                                                  (.bin (.ibin .add) (.bin (.ibin .lshr) idxAbs (.leaf (.i32 5))) (.leaf (.i32 3)))) =
                                                .vI32 (vsDirectBankForReg w) := by
                                              unfold symBankExpr vsDirectBankForReg at hB
                                              simp only [↓reduceIte, evalSymS_symSelectVal, evalSymS_symIcmp, evalSymS_symIbin,
                                                         hIdx, evalSymS, evalSymLeaf, evalSymBinary, evalIntBinOp] at hB ⊢
                                              exact hB
                                            simp only [hMc, hCert, hB', hL', hLt11, beq_self_eq_true, decide_true, Bool.and_self, ↓reduceIte, UInt32.zero_add]
                                            exact hBind (.ptr (.constBankDyn idxAbs (symLocalExpr mm true idxAbs) _))
                                              (.ptr (.constBank (vsDirectBankForReg w).toNat (vsDirectBankLocalOffset w) false))
                                              ⟨hIdxW, hOffD ▸ hOffW, hPtrW⟩ ⟨hMc, hCert, rfl, rfl⟩
                                              (by simp [evalSymVal, evalSymPtr, hB', hL'])
                                          | vBool _ | vF32 _ | vF16 _ | vUndef =>
                                            simp only [hMc, hCert, beq_self_eq_true, decide_true, Bool.and_self, ↓reduceIte, evalSymS, hIdx, evalSymBinary, evalSymTernary]
                                            exact hBind (.ptr (.constBankDyn idxAbs (symLocalExpr mm true idxAbs) _))
                                              (.vec []) ⟨hIdxW, hOffD ▸ hOffW, hPtrW⟩ ⟨hMc, hCert, rfl, rfl⟩
                                              (by simp [evalSymVal, evalSymPtr, evalSymS, hIdx, evalSymBinary, evalSymTernary])
                                        · cases hOk
                                      · cases hDisc
                                      · cases hOk
                                    · simp [hw3b] at hOk
                                  | _ => simp at hOk
                                · simp [hw5] at hOk
                              | _ => simp at hOk
                            | _ => simp at hOk
                          | _ => simp at hOk
                        · simp [hw3] at hOk
                      | _ => simp at hOk
                    | _ => simp at hOk
                  · simp [hw32] at hOk
                | _ => simp at hOk
              | _ => simp at hOk
            | bin bop idxAbs c5 =>
              cases bop <;> try simp at hOk
              rename_i ib; cases ib <;> try simp at hOk
              cases c5 with
              | leaf l5 =>
                cases l5 <;> try simp at hOk
                rename_i w5
                by_cases hw5 : w5 = 5
                · subst hw5
                  generalize hDisc : SymS.bin (.ibin .lshr) idxAbs (.leaf (.i32 5)) = d at hOk
                  split at hOk
                  · cases hDisc
                  · cases hDisc
                    split at hOk
                    · rename_i hCond
                      rcases hCond with ⟨⟨⟨⟨hVs, hMc⟩, hCert⟩, hNB⟩, hOff⟩
                      subst hVs
                      have hOffD : iv.asVec.getD 0 sUndef = symLocalExpr mm false idxAbs := by
                        simpa only [List.getD] using hOff
                      have hIdxW : symSWf ver idxAbs := hPtrW.1
                      simp only [evalSymPtr, hOffD]
                      cases hIdx : evalSymS O mm env irE hist idxAbs with
                      | vI32 w =>
                        have hWle := certI32Le_sound O mm env irE hist maxConstIdx idxAbs w hCert hIdx
                        have hW256 : w.toNat < 256 := by omega
                        have ⟨hB, hL', _⟩ := evalSymS_psDirectBank_roundtrip O mm env irE hist idxAbs w hIdx hW256
                        have hB' : evalSymS O mm env irE hist (.bin (.ibin .lshr) idxAbs (.leaf (.i32 5))) = .vI32 (w >>> 5) := by
                          unfold symBankExpr at hB
                          simp only [Bool.false_eq_true, ↓reduceIte, evalSymS_symIbin] at hB
                          exact hB
                        have hLtNB : (w >>> 5).toNat < nextBank := by
                          simp only [UInt32.toNat_shiftRight]; change w.toNat >>> 5 < nextBank
                          rw [Nat.shiftRight_eq_div_pow]; omega
                        simp only [hMc, hCert, hNB, hB', hL', hLtNB, Bool.not_false, decide_true, Bool.and_self, ↓reduceIte, UInt32.zero_add]
                        exact hBind (.ptr (.constBankDyn idxAbs (symLocalExpr mm false idxAbs) _))
                          (.ptr (.constBank (w >>> 5).toNat (w &&& 31) false))
                          ⟨hIdxW, hOffD ▸ hOffW, hPtrW⟩ ⟨hMc, hCert, rfl, rfl⟩
                          (by simp [evalSymVal, evalSymPtr, hB', hL'])
                      | vBool _ | vF32 _ | vF16 _ | vUndef =>
                        simp only [hMc, hCert, hNB, Bool.not_false, decide_true, Bool.and_self, ↓reduceIte, evalSymS, hIdx, evalSymBinary]
                        exact hBind (.ptr (.constBankDyn idxAbs (symLocalExpr mm false idxAbs) _))
                          (.vec []) ⟨hIdxW, hOffD ▸ hOffW, hPtrW⟩ ⟨hMc, hCert, rfl, rfl⟩
                          (by simp [evalSymVal, evalSymPtr, evalSymS, hIdx, evalSymBinary])
                    · cases hOk
                  · cases hOk
                · simp [hw5] at hOk
              | _ => simp at hOk
            | _ => simp at hOk
  | store ptrId valId =>
    simp only [hop] at hOk ⊢
    cases hP : symAirLookup? symSt.vals ptrId with
    | none => simp [hP] at hOk
    | some pv =>
      cases hV : symAirLookup? symSt.vals valId with
      | none => simp [hP, hV] at hOk
      | some vv =>
        simp only [hP, hV] at hOk ⊢
        have hPtrE : (airSt.vals ptrId).asPtr = match pv.asPtr with | some p => evalSymPtr O mm env irE hist p | none => none := by
          rw [hValsEq ptrId pv hP]; cases pv with
          | ptr p => simp only [evalSymVal, SymVal.asPtr]; cases evalSymPtr O mm env irE hist p <;> rfl
          | vec _ | agg _ => simp [evalSymVal, AirVal.asPtr, SymVal.asPtr]
        cases hPtr : pv.asPtr with
        | none =>
          simp only [hPtr] at hOk ⊢
          refine ⟨hLogWf, hLogF32, hValsWf, ?_⟩
          simp only [hMiss]
          exact ⟨airSt, by simp [hPtrE, hPtr], hValsEq, hScEq, hScLen, hDiscEq⟩
        | some sp =>
          have hNonScratch : (∀ s i, sp ≠ .scratch s i) →
              ∀ sid idx b, evalSymPtr O mm env irE hist sp ≠ some (.scratch sid idx b) := by
            intro hNS sid idx b heq
            cases sp with
            | scratch s i => exact absurd rfl (hNS s i)
            | constBuf _ _ => simp only [evalSymPtr] at heq; split at heq <;> cases heq
            | constBank _ _ _ => simp only [evalSymPtr] at heq; split at heq <;> cases heq
            | constBankChain bE _ =>
              simp only [evalSymPtr] at heq
              cases hEv : evalSymS O mm env irE hist bE <;> simp only [hEv] at heq <;> try cases heq
              split at heq <;> cases heq
            | constBankDyn _ _ _ => simp only [evalSymPtr] at heq; split at heq <;> cases heq
            | runtimeUniform _ _ => simp only [evalSymPtr] at heq; cases heq
            | rawStream _ _ => simp only [evalSymPtr] at heq; split at heq <;> cases heq
            | funcConst _ => simp only [evalSymPtr] at heq; cases heq
            | texture _ _ _ _ _ => simp only [evalSymPtr] at heq; cases heq
            | sampler _ => simp only [evalSymPtr] at heq; cases heq
          cases hSp : sp with
          | scratch sid idx =>
            simp only [hPtr] at hOk ⊢
            by_cases hTyOk : (vv.asVec.length == 4 &&
                vv.asVec.all (fun s => decide (s = sUndef ∨ symInferScalar inTy varTy s = some .float32))) = true
            · simp only [hTyOk, ↓reduceIte] at hOk ⊢
              have hVec4 : vv.asVec.length = 4 := eq_of_beq (Bool.and_eq_true _ _ |>.mp hTyOk).1
              have hAllF32 := List.all_eq_true.mp (Bool.and_eq_true _ _ |>.mp hTyOk).2
              have hVvW : symVWf ver vv.asVec := by
                have := (hValsWf valId vv hV).1; cases vv <;> first | exact this | (intro _ h; simp [SymVal.asVec] at h)
              have hVvE : (airSt.vals valId).asVec = evalSymV O mm env irE hist vv.asVec := by
                rw [hValsEq valId vv hV]; cases vv with
                | vec _ | agg _ => rfl
                | ptr p => simp only [evalSymVal, SymVal.asVec]; cases evalSymPtr O mm env irE hist p <;> rfl
              by_cases hFold : (isEntryBlock && symSt.scratchLog.isEmpty && isZeroF32x4Sym vv.asVec) = true
              · simp only [hFold, ↓reduceIte]
                rcases Bool.and_eq_true _ _ |>.mp hFold with ⟨hEBEmpty, hZero⟩
                have hEB : isEntryBlock = true := (Bool.and_eq_true _ _ |>.mp hEBEmpty).1
                have hEmpty : symSt.scratchLog = [] := List.isEmpty_iff.mp (Bool.and_eq_true _ _ |>.mp hEBEmpty).2
                have hZVec : vv.asVec = [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32] :=
                  isZeroF32x4Sym_eq hZero
                refine ⟨hLogWf, hLogF32, hValsWf, ?_⟩
                simp only [hMiss]
                rw [hPtrE, hPtr, hSp]; simp only [evalSymPtr]
                cases hI : evalSymS O mm env irE hist idx with
                | vI32 i =>
                  have hSc0Eq : airSt.scratches = sc0 := by
                    funext a b; rw [hScEq a b]; simp [hEmpty, evalScratchHistory]
                  refine ⟨_, rfl, hValsEq, ?_, ?_, hDiscEq⟩
                  · intro s' i'
                    simp only [hVvE, hZVec, evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf,
                               hSc0Eq, zeroScratch_store_id sc0 (hScZero hEB) sid i.toNat]
                    exact hSc0Eq ▸ hScEq s' i'
                  · intro s' i'
                    simp only [hVvE, hZVec, evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf,
                               hSc0Eq, zeroScratch_store_id sc0 (hScZero hEB) sid i.toNat]
                    exact hSc0Eq ▸ hScLen s' i'
                | vBool _ | vF32 _ | vF16 _ | vUndef =>
                  exact ⟨airSt, rfl, hValsEq, hScEq, hScLen, hDiscEq⟩
              · simp only [hFold, Bool.false_eq_true, ↓reduceIte]
                let wRec : ScratchWrite :=
                  { sid := sid, idx := idx
                    v0 := vv.asVec.getD 0 sUndef, v1 := vv.asVec.getD 1 sUndef
                    v2 := vv.asVec.getD 2 sUndef, v3 := vv.asVec.getD 3 sUndef }
                have hIdxW : symSWf ver idx := by
                  have hPw := (hValsWf ptrId pv hP).1
                  cases pv <;> simp [SymVal.asPtr] at hPtr
                  rw [hPtr, hSp] at hPw; exact hPw
                have hWLogF32 : scratchLogF32 inTy varTy (wRec :: symSt.scratchLog) := by
                  refine ⟨?_, hLogF32⟩
                  intro s hs; simp [wRec] at hs
                  have hMemG : ∀ k, k < 4 → vv.asVec.getD k sUndef ∈ vv.asVec := by
                    intro k hk; simp [List.getD, List.getElem?_eq_getElem (by omega : k < vv.asVec.length)]
                  rcases hs with rfl | rfl | rfl | rfl
                  · exact of_decide_eq_true (hAllF32 _ (hMemG 0 (by omega)))
                  · exact of_decide_eq_true (hAllF32 _ (hMemG 1 (by omega)))
                  · exact of_decide_eq_true (hAllF32 _ (hMemG 2 (by omega)))
                  · exact of_decide_eq_true (hAllF32 _ (hMemG 3 (by omega)))
                refine ⟨⟨hIdxW, symSWf_getD hVvW 0, symSWf_getD hVvW 1,
                         symSWf_getD hVvW 2, symSWf_getD hVvW 3, hLogWf⟩,
                        hWLogF32, ?_, ?_⟩
                · intro id v hl
                  exact ⟨symValWf_mono (Nat.le_succ _) (hValsWf id v hl).1, (hValsWf id v hl).2⟩
                · cases hIdxE : evalSymS O mm env irE hist idx with
                  | vI32 i =>
                    refine ⟨{ airSt with scratches := setScratch airSt.scratches sid i.toNat (airSt.vals valId).asVec },
                            by simp [hPtrE, hPtr, hSp, evalSymPtr, hIdxE], ?_, ?_, ?_, hDiscEq⟩
                    · intro id v hl
                      rw [evalSymVal_congr_hist O mm env irE _ _ ver
                            (fun a b c hle => evalScratchHistory_cons_old O mm env irE sc0 wRec symSt.scratchLog a b c hle)
                            v (hValsWf id v hl).1]
                      exact hValsEq id v hl
                    · intro s' i'
                      simp only [evalScratchHistory, List.length_cons]
                      rw [evalScratchHistory_fst O mm env irE sc0 symSt.scratchLog]
                      have hNotLe : ¬(symSt.scratchLog.length + 1 ≤ symSt.scratchLog.length) := by omega
                      rw [ite_eq_right hNotLe]
                      simp only [applyScratchStep]
                      have hCurSc : (fun a b => (evalScratchHistory O mm env irE sc0 symSt.scratchLog).2 a symSt.scratchLog.length b) = airSt.scratches := by
                        funext a b; exact (hScEq a b).symm
                      have hV4 : [evalSymS O mm env irE hist (vv.asVec.getD 0 sUndef),
                                  evalSymS O mm env irE hist (vv.asVec.getD 1 sUndef),
                                  evalSymS O mm env irE hist (vv.asVec.getD 2 sUndef),
                                  evalSymS O mm env irE hist (vv.asVec.getD 3 sUndef)] = (airSt.vals valId).asVec := by
                        rw [hVvE, ← evalSymS_getD_map, ← evalSymS_getD_map, ← evalSymS_getD_map, ← evalSymS_getD_map]
                        exact vec4_eta (evalSymV_length O mm env irE hist vv.asVec ▸ hVec4)
                      dsimp only [hist] at hV4 hIdxE
                      simp only [hCurSc, hV4, hIdxE]
                    · intro s' i'
                      unfold setScratch; dsimp only; split
                      · rw [hVvE, evalSymV_length, hVec4]
                      · exact hScLen s' i'
                  | vBool _ | vF32 _ | vF16 _ | vUndef =>
                    refine ⟨airSt, by simp [hPtrE, hPtr, hSp, evalSymPtr, hIdxE], ?_, ?_, hScLen, hDiscEq⟩
                    · intro id v hl
                      rw [evalSymVal_congr_hist O mm env irE _ _ ver
                            (fun a b c hle => evalScratchHistory_cons_old O mm env irE sc0 wRec symSt.scratchLog a b c hle)
                            v (hValsWf id v hl).1]
                      exact hValsEq id v hl
                    · intro s' i'
                      simp only [evalScratchHistory, List.length_cons]
                      rw [evalScratchHistory_fst O mm env irE sc0 symSt.scratchLog]
                      have hNotLe : ¬(symSt.scratchLog.length + 1 ≤ symSt.scratchLog.length) := by omega
                      rw [ite_eq_right hNotLe]
                      dsimp only [hist] at hIdxE
                      simp only [applyScratchStep, hIdxE]
                      exact hScEq s' i'
            · rw [hSp] at hOk
              simp only [hTyOk, Bool.false_eq_true, ↓reduceIte] at hOk
          | constBuf _ _ | constBank _ _ _ | constBankChain _ _ | constBankDyn _ _ _
          | runtimeUniform _ _ | rawStream _ _ | funcConst _ | texture _ _ _ _ _ | sampler _ =>
            simp only [hPtr] at hOk ⊢
            refine ⟨hLogWf, hLogF32, hValsWf, ?_⟩
            simp only [hMiss]
            refine ⟨airSt, ?_, hValsEq, hScEq, hScLen, hDiscEq⟩
            have hNoSc := hNonScratch (by intro s i heq; rw [hSp] at heq; cases heq)
            rw [hPtrE, hPtr]
            dsimp only
            cases hp : evalSymPtr O mm env irE hist sp with
            | none => rfl
            | some ap =>
              cases ap with
              | scratch sid idx b => exact absurd hp (hNoSc sid idx b)
              | _ => rfl

theorem symExecAirInst_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (cfg : IrModuleCfg) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (isVs isEntryBlock : Bool) (maxConstIdx : Nat)
    (vlk : Nat → Nat → Nat) (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (hEnv : envWellTyped O cfg env)
    (hInTy : ∀ iid t, inTy iid = some t → ∃ info, cfg.inputs[iid]? = some info ∧ t = irInputInfoScalar cfg.isVs info)
    (hVarTy : ∀ id lane, match varTy id with | some t => svalHasScalar t ((irE id).getD lane .vUndef) | none => True)
    (hSc0 : ∀ sid idx lane, svalHasScalar .float32 ((sc0 sid idx).getD lane .vUndef))
    (hScZero : isEntryBlock = true → ∀ sid idx, sc0 sid idx = [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32])
    (hVlk : vlkSound O irE vlk)
    (prevEmitBb : Nat) (symSt : SymAirState) (airSt : AirExecState) (inst : AirInst)
    (hMiss : symSt.term = .missing)
    (hMatch : airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy symSt (.cont airSt))
    (hOk : (symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy symSt inst).ok = true) :
    airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy
      (symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy symSt inst)
      (evalAirInst O mm isVs env prevEmitBb airSt inst) :=
  symExecAirInst_sound_aux O hL mm env cfg irE sc0 isVs isEntryBlock maxConstIdx
    vlk inTy varTy hEnv hInTy hVarTy hSc0 hScZero hVlk prevEmitBb symSt airSt inst hMiss hMatch hOk

theorem symExecAirBlock_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (cfg : IrModuleCfg) (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (isVs isEntryBlock : Bool) (maxConstIdx : Nat)
    (vlk : Nat → Nat → Nat) (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (hEnv : envWellTyped O cfg env)
    (hInTy : ∀ iid t, inTy iid = some t → ∃ info, cfg.inputs[iid]? = some info ∧ t = irInputInfoScalar cfg.isVs info)
    (hVarTy : ∀ id lane, match varTy id with | some t => svalHasScalar t ((irE id).getD lane .vUndef) | none => True)
    (hSc0 : ∀ sid idx lane, svalHasScalar .float32 ((sc0 sid idx).getD lane .vUndef))
    (hScZero : isEntryBlock = true → ∀ sid idx, sc0 sid idx = [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32])
    (hVlk : vlkSound O irE vlk)
    (prevEmitBb : Nat) (seedVals : List (Nat × SymVal)) (airSt0 : AirExecState)
    (insts : List AirInst)
    (hSeed : airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy
      { vals := seedVals, scratchLog := [], term := .missing, discarded := false, ok := true } (.cont airSt0))
    (hOk : (symExecAirBlock mm isVs isEntryBlock maxConstIdx vlk inTy varTy seedVals insts).ok = true) :
    airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy
      (symExecAirBlock mm isVs isEntryBlock maxConstIdx vlk inTy varTy seedVals insts)
      (evalAirBlock O mm isVs env prevEmitBb airSt0 insts) := by
  have hStickOk : ∀ (xs : List AirInst) (s : SymAirState), s.ok = false →
      (xs.foldl (symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy) s).ok = false := by
    intro xs; induction xs with
    | nil => intro s hs; exact hs
    | cons x rest ih =>
      intro s hs; simp only [List.foldl_cons]
      apply ih; simp [symExecAirInst, hs]
  have hStickTerm : ∀ (xs : List AirInst) (s : SymAirState), s.term ≠ .missing →
      xs.foldl (symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy) s = s := by
    intro xs; induction xs with
    | nil => intro _ _; rfl
    | cons x rest ih =>
      intro s ht; simp only [List.foldl_cons]
      have hStep : symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy s x = s := by
        unfold symExecAirInst
        cases s.ok
        · rfl
        · cases h : s.term with
          | missing => exact absurd h ht
          | ret _ | br _ | condBr _ _ _ => rfl
      rw [hStep]; exact ih s ht
  have hFold : ∀ (xs : List AirInst) (symSt : SymAirState) (airSt : AirExecState),
      symSt.term = .missing →
      airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy symSt (.cont airSt) →
      (xs.foldl (symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy) symSt).ok = true →
      airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy
        (xs.foldl (symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy) symSt)
        (evalAirBlock O mm isVs env prevEmitBb airSt xs) := by
    intro xs; induction xs with
    | nil => intro symSt airSt _ hM _; exact hM
    | cons inst rest ih =>
      intro symSt airSt hMiss hM hFoldOk
      let symSt' := symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy symSt inst
      have hHeadOk : symSt'.ok = true := by
        cases h : symSt'.ok with
        | true => rfl
        | false =>
          simp only [List.foldl_cons] at hFoldOk
          rw [hStickOk rest symSt' h] at hFoldOk; cases hFoldOk
      have hM' := symExecAirInst_sound O hL mm env cfg irE sc0 isVs isEntryBlock maxConstIdx
        vlk inTy varTy hEnv hInTy hVarTy hSc0 hScZero hVlk prevEmitBb symSt airSt inst hMiss hM hHeadOk
      simp only [List.foldl_cons, evalAirBlock] at hFoldOk ⊢
      cases ht : symSt'.term with
      | missing =>
        dsimp only [symSt'] at ht
        rcases hM' with ⟨h1, h2, h3, hBody⟩
        rw [ht] at hBody
        rcases hBody with ⟨airSt', hStep, hRest⟩
        rw [hStep]
        exact ih symSt' airSt' ht ⟨h1, h2, h3, by rw [ht]; exact ⟨airSt', rfl, hRest⟩⟩ hFoldOk
      | br tgt =>
        rw [hStickTerm rest symSt' (by simp [ht])]
        dsimp only [symSt'] at ht
        rcases hM' with ⟨h1, h2, h3, hBody⟩
        rw [ht] at hBody
        rcases hBody with ⟨airSt', hStep, hRest⟩
        rw [hStep]
        exact ⟨h1, h2, h3, by rw [ht]; exact ⟨airSt', rfl, hRest⟩⟩
      | condBr c t e =>
        rw [hStickTerm rest symSt' (by simp [ht])]
        dsimp only [symSt'] at ht
        rcases hM' with ⟨h1, h2, h3, hBody⟩
        rw [ht] at hBody
        rcases hBody with ⟨airSt', hStep, hRest⟩
        rw [hStep]
        exact ⟨h1, h2, h3, by rw [ht]; exact ⟨airSt', rfl, hRest⟩⟩
      | ret fs =>
        rw [hStickTerm rest symSt' (by simp [ht])]
        dsimp only [symSt'] at ht
        rcases hM' with ⟨h1, h2, h3, hBody⟩
        rw [ht] at hBody
        rcases hBody with ⟨airSt', hStep, hRest⟩
        rw [hStep]
        exact ⟨h1, h2, h3, by rw [ht]; exact ⟨airSt', rfl, hRest⟩⟩
  exact hFold insts _ airSt0 rfl hSeed hOk

end Dxmt9AirValidator
