import Dxmt9CrossValidator.ShaderUsageFacts

/-!
# Shader ↔ TBDR Cross-Domain Soundness Theorems (`Dxmt9CrossValidator.TileEquivProof`)

Composes the 4 certified validator proof suites under a single machine-checked
chain:
- `Dxmt9D3dbcValidator` (D3DBC decode & lowering)
- `Dxmt9AirValidator` (SSA IR ↔ Direct AIR forward simulation)
- `Dxmt9MslValidator` (SSA IR ↔ Runtime ABI ↔ MSL binding/semantics)
- `Dxmt9TbdrValidator` (Metal 4 TBDR memory & observation preservation)
-/

namespace Dxmt9CrossValidator

open Dxmt9AirValidator
open Dxmt9MslValidator
open Dxmt9D3dbcValidator
open Dxmt9TbdrValidator

-- ── 1. Fused Tile-Input Equivalence (`evalIr O mm irSerial = evalIr O mm irFused`) ──

private theorem and_true_inv {a b : Bool} (h : (a && b) = true) : a = true ∧ b = true :=
  (Bool.and_eq_true a b).mp h

private theorem eqB_true {α : Type} [DecidableEq α] {a b : α} (h : eqB a b = true) : a = b :=
  of_decide_eq_true h

private theorem eqB_false {α : Type} [DecidableEq α] {a b : α} (h : eqB a b = false) : a ≠ b :=
  of_decide_eq_false h

private theorem eqB_eq_false_of_ne {α : Type} [DecidableEq α] {a b : α} (h : a ≠ b) :
    eqB a b = false :=
  decide_eq_false h

private theorem getElem_compat_of_all {fusedPairs : List (Nat × Nat)}
    {sArr fArr : Array IrSamplerInfo}
    (h : irFusedSamplersCompatible fusedPairs sArr fArr = true) (sid : Nat) :
    match sArr[sid]?, fArr[sid]? with
    | none, none => True
    | some sdS, some sdF => irFusedSamplerCompat fusedPairs sdS sdF = true
    | _, _ => False := by
  unfold irFusedSamplersCompatible at h
  obtain ⟨hSzB, hAll⟩ := and_true_inv h
  have hSz : sArr.size = fArr.size := eqB_true hSzB
  by_cases hLt : sid < sArr.size
  · have hLtF : sid < fArr.size := hSz ▸ hLt
    have hI := List.all_eq_true.mp hAll sid (List.mem_range.mpr hLt)
    rw [Array.getElem?_eq_getElem hLt, Array.getElem?_eq_getElem hLtF] at hI ⊢
    exact hI
  · have hLtF : ¬(sid < fArr.size) := hSz ▸ hLt
    simp [Array.getElem?_eq_none (Nat.le_of_not_lt hLt),
          Array.getElem?_eq_none (Nat.le_of_not_lt hLtF)]

theorem evalIrSampleVal_fused_tile_equiv (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (outScalar : ScalarType) (sid : Nat) (kind : SampleKind)
    (cVal : VecVal) (bVal dxVal dyVal : Option VecVal) (proj flip2D : Bool)
    (hSamp : irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true)
    (hContract : TileSample1To1Contract O env fusedPairs)
    (hKindScalar : ∀ sdS sdF, sIr.samplers[sid]? = some sdS → fIr.samplers[sid]? = some sdF →
      sdS.fusedTileSlot ≠ sdF.fusedTileSlot → kind ≠ .fetch4 ∧ outScalar ≠ .float16) :
    evalIrSampleVal O mm sIr.toCfg env outScalar sid kind cVal bVal dxVal dyVal proj flip2D =
    evalIrSampleVal O mm fIr.toCfg env outScalar sid kind cVal bVal dxVal dyVal proj flip2D := by
  have hCompat := getElem_compat_of_all hSamp sid
  unfold evalIrSampleVal
  dsimp only [IrModule.toCfg]
  cases hS : sIr.samplers[sid]? with
  | none =>
    cases hF : fIr.samplers[sid]? with
    | none => rfl
    | some _ => rw [hS, hF] at hCompat; cases hCompat
  | some sdS =>
    cases hF : fIr.samplers[sid]? with
    | none => rw [hS, hF] at hCompat; cases hCompat
    | some sdF =>
      rw [hS, hF] at hCompat
      dsimp only at hCompat ⊢
      unfold irFusedSamplerCompat at hCompat
      obtain ⟨h0, hSlot⟩ := and_true_inv hCompat
      obtain ⟨h0, hHfB⟩ := and_true_inv h0
      obtain ⟨h0, hShB⟩ := and_true_inv h0
      obtain ⟨h0, hDB⟩ := and_true_inv h0
      obtain ⟨hIdxB, hTyB⟩ := and_true_inv h0
      have hIdx : sdS.index = sdF.index := eqB_true hIdxB
      have hTy : sdS.texType = sdF.texType := eqB_true hTyB
      have hD : sdS.isDepth = sdF.isDepth := eqB_true hDB
      have hSh : sdS.isShadow = sdF.isShadow := eqB_true hShB
      have hHf : sdS.isHalf = sdF.isHalf := eqB_true hHfB
      by_cases hSame : sdS.fusedTileSlot = sdF.fusedTileSlot
      · have hEqSd : sdS = sdF := by
          cases sdS; cases sdF; dsimp only at hIdx hTy hD hSh hHf hSame
          rw [hIdx, hTy, hD, hSh, hHf, hSame]
        rw [hEqSd]
      · have hSameB : eqB sdS.fusedTileSlot sdF.fusedTileSlot = false :=
          eqB_eq_false_of_ne hSame
        rw [hSameB, Bool.false_or] at hSlot
        cases hSF : sdS.fusedTileSlot with
        | some _ => rw [hSF] at hSlot; cases hSlot
        | none =>
          cases hFF : sdF.fusedTileSlot with
          | none => rw [hSF, hFF] at hSlot; cases hSlot
          | some k =>
            rw [hSF, hFF] at hSlot
            dsimp only at hSlot ⊢
            obtain ⟨h0, hHfNot⟩ := and_true_inv hSlot
            obtain ⟨h0, hShNot⟩ := and_true_inv h0
            obtain ⟨h0, hDNot⟩ := and_true_inv h0
            obtain ⟨hMemB, hTwoDB⟩ := and_true_inv h0
            have hMem : (sdS.index, k) ∈ fusedPairs := List.contains_iff_mem.mp hMemB
            have hTwoD : sdS.texType = .twoD := eqB_true hTwoDB
            have hDFalse : sdS.isDepth = false := by
              cases hdx : sdS.isDepth <;> simp_all
            have hShFalse : sdS.isShadow = false := by
              cases hsx : sdS.isShadow <;> simp_all
            have hHfFalse : sdS.isHalf = false := by
              cases hhx : sdS.isHalf <;> simp_all
            have ⟨hNotFetch4, hNotF16⟩ := hKindScalar sdS sdF hS hF hSame
            have hFetch4B : (kind == SampleKind.fetch4) = false := by
              cases kind with
              | fetch4 => exact absurd rfl hNotFetch4
              | plain | bias | lod | project | grad => rfl
            have hF16B : (outScalar == ScalarType.float16) = false := by
              cases outScalar with
              | float16 => exact absurd rfl hNotF16
              | void | bool | int32 | uint32 | float32 => rfl
            rw [hTwoD, hDFalse, hShFalse, hHfFalse, hFetch4B, hF16B]
            simp only [Bool.false_and, Bool.false_eq_true, ↓reduceIte]
            cases kind with
            | fetch4 => exact absurd rfl hNotFetch4
            | grad =>
              exact hContract sdS.index k _ hMem rfl rfl rfl rfl rfl (by intro hc; cases hc)
            | plain =>
              exact hContract sdS.index k _ hMem rfl rfl rfl rfl rfl (by intro hc; cases hc)
            | bias =>
              exact hContract sdS.index k _ hMem rfl rfl rfl rfl rfl (by intro hc; cases hc)
            | lod =>
              exact hContract sdS.index k _ hMem rfl rfl rfl rfl rfl (by intro hc; cases hc)
            | project =>
              exact hContract sdS.index k _ hMem rfl rfl rfl rfl rfl (by intro hc; cases hc)

private theorem toCfg_eq_fields {sIr fIr : IrModule} {fusedPairs : List (Nat × Nat)}
    (hValid : irFusedReplacementValid sIr fIr fusedPairs = true) :
    fIr.toCfg = { sIr.toCfg with samplers := fIr.samplers } ∧
    sIr.blocks = fIr.blocks ∧
    sIr.insts = fIr.insts ∧
    sIr.extraVsPosField = fIr.extraVsPosField ∧
    sIr.extraFsColorField = fIr.extraFsColorField ∧
    sIr.outFieldCount = fIr.outFieldCount ∧
    irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true ∧
    irFusedInstsCompatible sIr fIr = true := by
  unfold irFusedReplacementValid at hValid
  obtain ⟨h, hInsts⟩ := and_true_inv hValid
  obtain ⟨h, hSamp⟩ := and_true_inv h
  obtain ⟨h, hVss⟩ := and_true_inv h
  obtain ⟨h, hVds⟩ := and_true_inv h
  obtain ⟨h, hRbp⟩ := and_true_inv h
  obtain ⟨h, hUci⟩ := and_true_inv h
  obtain ⟨h, hUdb⟩ := and_true_inv h
  obtain ⟨h, hRtc⟩ := and_true_inv h
  obtain ⟨h, hMc⟩ := and_true_inv h
  obtain ⟨h, hOfc⟩ := and_true_inv h
  obtain ⟨h, hEfc⟩ := and_true_inv h
  obtain ⟨h, hEvp⟩ := and_true_inv h
  obtain ⟨h, hBl⟩ := and_true_inv h
  obtain ⟨h, hDf⟩ := and_true_inv h
  obtain ⟨h, hSc⟩ := and_true_inv h
  obtain ⟨h, hOut⟩ := and_true_inv h
  obtain ⟨h, hIn⟩ := and_true_inv h
  obtain ⟨h, _hMin⟩ := and_true_inv h
  obtain ⟨hVs, _hMaj⟩ := and_true_inv h
  have hInstEq : sIr.insts = fIr.insts := by
    unfold irFusedInstsCompatible at hInsts
    exact eqB_true (and_true_inv hInsts).1
  have hCfg : fIr.toCfg = { sIr.toCfg with samplers := fIr.samplers } := by
    unfold IrModule.toCfg
    simp only [eqB_true hVs, eqB_true hIn, eqB_true hOut,
               eqB_true hSc, eqB_true hDf, eqB_true hMc,
               eqB_true hRtc, eqB_true hUdb, eqB_true hUci,
               eqB_true hRbp, eqB_true hVds, eqB_true hVss]
  exact ⟨hCfg, eqB_true hBl, hInstEq, eqB_true hEvp,
         eqB_true hEfc, eqB_true hOfc, hSamp, hInsts⟩

private theorem evalIrInstNonPhi_samplers_irrel (O : ExtOracle) (mm : MathMode)
    (cfg : IrModuleCfg) (samplers' : Array IrSamplerInfo)
    (tyOf : Nat → Option ValueType) (env : RuntimeEnv) (st : IrExecState)
    (inst : IrInst)
    (hNotSample : ∀ sid kind coord b dx dy proj flip,
      inst.payload ≠ .sampleTex sid kind coord b dx dy proj flip) :
    evalIrInstNonPhi O mm cfg tyOf env st inst =
    evalIrInstNonPhi O mm { cfg with samplers := samplers' } tyOf env st inst := by
  unfold evalIrInstNonPhi
  cases hPay : inst.payload with
  | sampleTex sid kind coord b dx dy proj flip => exact absurd hPay (hNotSample _ _ _ _ _ _ _ _)
  | constFloat _ | constFloat4 _ _ _ _ | constInt _ | constUInt _ | constBool _
  | loadInput _ | loadConstFloat _ _ | loadConstInt _ | loadConstBool _
  | loadScratch _ _ | storeScratch _ _ _ _ | unaryOp _ _ | binaryOp _ _ _
  | ternaryOp _ _ _ _ | swizzle _ _ _ _ _ _ | extractLane _ _ | constructVec _ _ _ _ _
  | writeMaskMerge _ _ _ | discard _ | storeOutput _ _ | loadRuntimeUniform _ _ _
  | loadFunctionConstant _ | loadVertexStream _ _ _ _ _ | phi _ =>
    rfl

theorem evalIrInstNonPhi_fused_tile_equiv (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (tyOf : Nat → Option ValueType) (st : IrExecState)
    (inst : IrInst) (hMem : inst ∈ sIr.insts.toList) (hLive : inst.dead = false)
    (hValid : irFusedReplacementValid sIr fIr fusedPairs = true)
    (hContract : TileSample1To1Contract O env fusedPairs) :
    evalIrInstNonPhi O mm sIr.toCfg tyOf env st inst =
    evalIrInstNonPhi O mm fIr.toCfg tyOf env st inst := by
  obtain ⟨hCfg, _, _, _, _, _, hSamp, hInsts⟩ := toCfg_eq_fields hValid
  cases hPay : inst.payload with
  | sampleTex sid kind coord biasOpt ddxOpt ddyOpt proj flip2D =>
    unfold irFusedInstsCompatible at hInsts
    have hInstOk := List.all_eq_true.mp (and_true_inv hInsts).2 inst hMem
    rw [hLive] at hInstOk
    simp only [hPay, Bool.false_eq_true, ↓reduceIte] at hInstOk
    unfold evalIrInstNonPhi
    simp only [hPay]
    have hSub := evalIrSampleVal_fused_tile_equiv O mm sIr fIr fusedPairs env inst.ty.scalar
      sid kind
      (match (tyOf coord).map ValueType.scalar with
       | some .float16 => (st.vals coord).map (toF32 O)
       | _ => st.vals coord)
      (biasOpt.map fun id =>
        match (tyOf id).map ValueType.scalar with
        | some .float16 => (st.vals id).map (toF32 O)
        | _ => st.vals id)
      (ddxOpt.map fun id =>
        match (tyOf id).map ValueType.scalar with
        | some .float16 => (st.vals id).map (toF32 O)
        | _ => st.vals id)
      (ddyOpt.map fun id =>
        match (tyOf id).map ValueType.scalar with
        | some .float16 => (st.vals id).map (toF32 O)
        | _ => st.vals id)
      proj flip2D hSamp hContract (by
        intro sdS sdF hS hF hNe
        have hBne : eqB sdS.fusedTileSlot sdF.fusedTileSlot = false :=
          eqB_eq_false_of_ne hNe
        simp only [hS, hF, hBne, Bool.false_eq_true, ↓reduceIte] at hInstOk
        obtain ⟨hNf, hNs⟩ := and_true_inv hInstOk
        exact ⟨eqB_false (by cases hb : eqB kind .fetch4 <;> simp [hb] at hNf ⊢),
               eqB_false (by cases hb : eqB inst.ty.scalar .float16 <;> simp [hb] at hNs ⊢)⟩)
    exact congrArg (fun val => { st with vals := setVal st.vals inst.result val }) hSub
  | _ =>
    rw [hCfg]
    exact evalIrInstNonPhi_samplers_irrel O mm sIr.toCfg fIr.samplers tyOf env st inst
      (by intro _ _ _ _ _ _ _ _ hc; rw [hPay] at hc; cases hc)

theorem evalIrInst_fused_tile_equiv (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (instIdx : Nat)
    (hValid : irFusedReplacementValid sIr fIr fusedPairs = true)
    (hContract : TileSample1To1Contract O env fusedPairs) :
    evalIrInst O mm sIr env prevBb st instIdx =
    evalIrInst O mm fIr env prevBb st instIdx := by
  obtain ⟨_, _, hInstEq, _, _, _, _, _⟩ := toCfg_eq_fields hValid
  unfold evalIrInst
  rw [hInstEq]
  cases hi : fIr.insts[instIdx]? with
  | none => rfl
  | some inst =>
    by_cases hDead : inst.dead = true
    · simp [hDead]
    · have hLive : inst.dead = false := Bool.eq_false_iff.mpr hDead
      simp only [hLive, Bool.false_eq_true, ↓reduceIte]
      have hMem : inst ∈ sIr.insts.toList := by
        rw [hInstEq]
        exact Array.mem_toList_iff.mpr (Array.mem_of_getElem? hi)
      have hNonPhi := evalIrInstNonPhi_fused_tile_equiv O mm sIr fIr fusedPairs env
        (fun j => fIr.insts[j]?.map (·.ty)) st inst hMem hLive hValid hContract
      rw [hNonPhi]

theorem evalIrBlock_fused_tile_equiv (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (insts : List Nat)
    (hValid : irFusedReplacementValid sIr fIr fusedPairs = true)
    (hContract : TileSample1To1Contract O env fusedPairs) :
    evalIrBlock O mm sIr env prevBb st insts =
    evalIrBlock O mm fIr env prevBb st insts := by
  have hStep : ∀ (s0 : IrExecState) (x : Nat),
      evalIrInst O mm sIr env prevBb s0 x = evalIrInst O mm fIr env prevBb s0 x :=
    fun s0 x => evalIrInst_fused_tile_equiv O mm sIr fIr fusedPairs env prevBb s0 x hValid hContract
  unfold evalIrBlock
  have hFn : evalIrInst O mm sIr env prevBb = evalIrInst O mm fIr env prevBb := by
    funext s0 x; exact hStep s0 x
  rw [hFn]

theorem evalIrFrom_fused_tile_equiv (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (fuel curBb prevBb : Nat) (st : IrExecState)
    (hValid : irFusedReplacementValid sIr fIr fusedPairs = true)
    (hContract : TileSample1To1Contract O env fusedPairs) :
    evalIrFrom O mm sIr env fuel curBb prevBb st =
    evalIrFrom O mm fIr env fuel curBb prevBb st := by
  obtain ⟨_, hBl, _, hEvp, hEfc, hOfc, _, _⟩ := toCfg_eq_fields hValid
  induction fuel generalizing curBb prevBb st with
  | zero => rfl
  | succ k ih =>
    unfold evalIrFrom
    rw [hBl]
    cases hb : fIr.blocks[curBb]? with
    | none => rfl
    | some bb =>
      dsimp only
      rw [evalIrBlock_fused_tile_equiv O mm sIr fIr fusedPairs env prevBb st bb.insts hValid hContract]
      cases bb.term with
      | ret =>
        have hFin : ∀ outs, finalizeIrOutputs sIr outs = finalizeIrOutputs fIr outs := by
          intro outs; unfold finalizeIrOutputs; rw [hEvp, hEfc, hOfc]
        rw [hFin]
      | br tgt =>
        exact ih tgt curBb _
      | condBr c t e =>
        exact ih _ curBb _

theorem evalIr_fused_tile_equiv (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (fuel : Nat)
    (hValid : irFusedReplacementValid sIr fIr fusedPairs = true)
    (hContract : TileSample1To1Contract O env fusedPairs) :
    evalIr O mm sIr env fuel = evalIr O mm fIr env fuel :=
  evalIrFrom_fused_tile_equiv O mm sIr fIr fusedPairs env fuel 0 0 initIrState hValid hContract

-- ── 2. Discard & Sampler Soundness ───────────────────────────────────────────

private theorem opt_vals_discarded {st : IrExecState} {res : Nat}
    (v : Option VecVal) (h : st.discarded = false) :
    (match v with
     | some outV => { st with vals := setVal st.vals res outV }
     | none => st).discarded = false := by
  cases v <;> exact h

private theorem evalIrInstNonPhi_discarded_of_not_discard (O : ExtOracle) (mm : MathMode)
    (cfg : IrModuleCfg) (tyOf : Nat → Option ValueType) (env : RuntimeEnv)
    (st : IrExecState) (inst : IrInst)
    (hNd : st.discarded = false) (hNotD : ∀ c, inst.payload ≠ .discard c) :
    (evalIrInstNonPhi O mm cfg tyOf env st inst).discarded = false := by
  cases inst with
  | mk res ty dead pay =>
    unfold evalIrInstNonPhi
    cases pay with
    | discard c => exact absurd rfl (hNotD c)
    | storeScratch sid idxId valId mask =>
      dsimp only
      by_cases hm : (mask == 0) = true
      · simp only [hm, ↓reduceIte]; exact hNd
      · simp only [hm]
        cases (st.vals idxId).getD 0 .vUndef <;> exact hNd
    | storeOutput _ _ =>
      dsimp only
      exact hNd
    | constFloat _ | constFloat4 _ _ _ _ | constInt _ | constUInt _ | constBool _
    | loadInput _ | loadConstFloat _ _ | loadConstInt _ | loadConstBool _
    | loadScratch _ _ | unaryOp _ _ | binaryOp _ _ _ | ternaryOp _ _ _ _
    | swizzle _ _ _ _ _ _ | extractLane _ _ | constructVec _ _ _ _ _
    | writeMaskMerge _ _ _ | sampleTex _ _ _ _ _ _ _ _ | loadRuntimeUniform _ _ _
    | loadFunctionConstant _ | loadVertexStream _ _ _ _ _ | phi _ =>
      dsimp only
      first | exact hNd | exact opt_vals_discarded _ hNd

theorem evalIrInst_preserves_not_discarded (O : ExtOracle) (mm : MathMode)
    (m : IrModule) (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (instIdx : Nat)
    (hNd : st.discarded = false) (hNoDisc : irMayDiscard m = false) :
    (evalIrInst O mm m env prevBb st instIdx).discarded = false := by
  unfold evalIrInst
  cases hi : m.insts[instIdx]? with
  | none => exact hNd
  | some inst =>
    by_cases hDead : inst.dead = true
    · simp [hDead, hNd]
    · have hLive : inst.dead = false := Bool.eq_false_iff.mpr hDead
      simp only [hLive, Bool.false_eq_true, ↓reduceIte]
      have hMem : inst ∈ m.insts.toList := Array.mem_toList_iff.mpr (Array.mem_of_getElem? hi)
      have hNotD : ∀ c, inst.payload ≠ .discard c := by
        intro c hc
        have hTrue : irMayDiscard m = true := by
          unfold irMayDiscard
          exact List.any_eq_true.mpr ⟨inst, hMem, by simp [hLive, hc]⟩
        rw [hNoDisc] at hTrue; cases hTrue
      have hNonPhi := evalIrInstNonPhi_discarded_of_not_discard O mm m.toCfg
        (fun j => m.insts[j]?.map (·.ty)) env st inst hNd hNotD
      generalize evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st inst = st'
        at hNonPhi ⊢
      cases inst.payload with
      | phi incoming =>
        dsimp only
        cases incoming.find? (fun e => e.1 == prevBb) <;> exact hNd
      | _ => exact hNonPhi

theorem irMayDiscard_false_no_discard (O : ExtOracle) (mm : MathMode)
    (m : IrModule) (env : RuntimeEnv) (fuel : Nat) (obs : FinalObs)
    (hNoDisc : irMayDiscard m = false)
    (hRun : evalIr O mm m env fuel = .done obs) :
    obs.discarded = false := by
  have hAux : ∀ (f cur prev : Nat) (st : IrExecState),
      st.discarded = false →
      evalIrFrom O mm m env f cur prev st = .done obs →
      obs.discarded = false := by
    intro f
    induction f with
    | zero => intro _ _ _ _ h; cases h
    | succ k ih =>
      intro cur prev st hNd h
      unfold evalIrFrom at h
      cases hb : m.blocks[cur]? with
      | none => simp [hb] at h
      | some bb =>
        simp only [hb] at h
        have hBlockNd : (evalIrBlock O mm m env prev st bb.insts).discarded = false := by
          unfold evalIrBlock
          have hFold : ∀ (xs : List Nat) (s0 : IrExecState), s0.discarded = false →
              (xs.foldl (evalIrInst O mm m env prev) s0).discarded = false := by
            intro xs
            induction xs with
            | nil => intro s0 hs; exact hs
            | cons y ys ihy =>
              intro s0 hs
              simp only [List.foldl_cons]
              exact ihy _ (evalIrInst_preserves_not_discarded O mm m env prev s0 y hs hNoDisc)
          exact hFold bb.insts st hNd
        cases ht : bb.term with
        | ret =>
          simp only [ht] at h
          injection h with hObs
          rw [← hObs]; exact hBlockNd
        | br tgt =>
          simp only [ht] at h
          exact ih tgt cur _ hBlockNd h
        | condBr c t e =>
          simp only [ht] at h
          exact ih _ cur _ hBlockNd h
  exact hAux fuel 0 0 initIrState rfl hRun

theorem air_no_discard_of_irMayDiscard_false (O : ExtOracle) (hL : LawfulOracle O)
    (mm : MathMode) (env : RuntimeEnv) (preIr expIr : IrModule) (air : AirModule)
    (w : TranslationWitness)
    (hEnv : envWellTyped O expIr.toCfg env)
    (hInLen : ∀ iid info, expIr.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes)
    (hAirInLen : ∀ iid kt lanes dt, AirParamRole.input iid kt lanes dt ∈ air.params.toList →
      (env.inputVal iid).length = lanes)
    (hVal : validateIrToAir mm preIr expIr air w = true)
    (hNoDisc : irMayDiscard preIr = false)
    (fuelIr fuelAir : Nat) (obsIr obsAir : FinalObs)
    (hIr : evalIr O mm preIr env fuelIr = .done obsIr)
    (hAir : evalAir O mm air env fuelAir = .done obsAir) :
    obsAir.discarded = false := by
  have hEq := validateIrToAir_obs_unique O hL mm env preIr expIr air w hEnv hInLen hAirInLen hVal
    fuelIr fuelAir obsIr obsAir hIr hAir
  rw [← hEq]
  exact irMayDiscard_false_no_discard O mm preIr env fuelIr obsIr hNoDisc hIr

private def extSamplerStep (m : IrModule) (a : Nat) (i : IrInst) : Nat :=
  if i.dead then a
  else match i.payload with
    | .sampleTex s _ _ _ _ _ _ _ =>
      match m.samplers[s]? with
      | some d => if d.fusedTileSlot.isNone then a ||| irSamplerBit m.isVs d.index else a
      | none => a
    | _ => a

private theorem bit_sub_and_or (x y z : Nat) (h : (x &&& y) = x) :
    (x &&& (y ||| z)) = x := by
  apply Nat.eq_of_testBit_eq
  intro b
  have hb := congrArg (fun n => n.testBit b) h
  simp only [Nat.testBit_and, Nat.testBit_or] at hb ⊢
  cases hx : x.testBit b with
  | false => simp
  | true =>
    have hy : y.testBit b = true := by simpa [hx] using hb
    simp [hy]

theorem irLiveExternalSamplerMask_sound (m : IrModule) (inst : IrInst) (sd : IrSamplerInfo)
    (sid : Nat) (kind : SampleKind) (coord : Nat)
    (b dx dy : Option Nat) (proj flip2D : Bool) (claimedMask : Nat)
    (hCov : (irLiveExternalSamplerMask m &&& claimedMask) = irLiveExternalSamplerMask m)
    (hMem : inst ∈ m.insts.toList) (hLive : inst.dead = false)
    (hPay : inst.payload = .sampleTex sid kind coord b dx dy proj flip2D)
    (hSd : m.samplers[sid]? = some sd) (hExt : sd.fusedTileSlot = none) :
    (irSamplerBit m.isVs sd.index &&& claimedMask) = irSamplerBit m.isVs sd.index := by
  have hStepMono : ∀ (x a : Nat) (i : IrInst),
      (x &&& a) = x → (x &&& extSamplerStep m a i) = x := by
    intro x a i hxa
    unfold extSamplerStep
    by_cases hd : i.dead = true
    · simp only [hd, ↓reduceIte]; exact hxa
    · have hl : i.dead = false := Bool.eq_false_iff.mpr hd
      simp only [hl, Bool.false_eq_true, ↓reduceIte]
      cases hp : i.payload with
      | sampleTex s _ _ _ _ _ _ _ =>
        dsimp only
        cases hs : m.samplers[s]? with
        | none => exact hxa
        | some d =>
          dsimp only
          cases hf : d.fusedTileSlot with
          | some _ => exact hxa
          | none =>
            exact bit_sub_and_or x a (irSamplerBit m.isVs d.index) hxa
      | _ => exact hxa
  have hSubElem : ∀ (xs : List IrInst) (acc : Nat),
      (irSamplerBit m.isVs sd.index &&& acc) = irSamplerBit m.isVs sd.index ∨ inst ∈ xs →
      (irSamplerBit m.isVs sd.index &&& xs.foldl (extSamplerStep m) acc) =
        irSamplerBit m.isVs sd.index := by
    intro xs
    induction xs with
    | nil =>
      intro acc h
      rcases h with hAcc | hM
      · exact hAcc
      · cases hM
    | cons y ys ih =>
      intro acc h
      simp only [List.foldl_cons]
      rcases h with hAcc | hM
      · exact ih _ (Or.inl (hStepMono _ acc y hAcc))
      · rcases List.mem_cons.mp hM with rfl | hTail
        · apply ih
          left
          unfold extSamplerStep
          simp only [hLive, hPay, hSd, hExt, Bool.false_eq_true, ↓reduceIte, Option.isNone_none]
          apply Nat.eq_of_testBit_eq
          intro bit
          rw [Nat.testBit_and, Nat.testBit_or]
          cases (irSamplerBit m.isVs sd.index).testBit bit <;> simp
        · exact ih _ (Or.inr hTail)
  have hInExt : (irSamplerBit m.isVs sd.index &&& irLiveExternalSamplerMask m) =
      irSamplerBit m.isVs sd.index :=
    hSubElem m.insts.toList 0 (Or.inr hMem)
  apply Nat.eq_of_testBit_eq
  intro bit
  have hb1 := congrArg (fun n => n.testBit bit) hInExt
  have hb2 := congrArg (fun n => n.testBit bit) hCov
  simp only [Nat.testBit_and] at hb1 hb2 ⊢
  cases h0 : (irSamplerBit m.isVs sd.index).testBit bit with
  | false => simp
  | true =>
    have hExtB : (irLiveExternalSamplerMask m).testBit bit = true := by
      simpa [h0] using hb1
    simpa [hExtB] using hb2

-- ── 3. Cross-Bundle Master Soundness & 5-Stage Composition Theorems ──────────

theorem validateCrossBundle_ok_iff (b : CrossBundle) :
    validateCrossBundle b = true ↔ validateCrossBundleWithReason b = .ok () := by
  unfold validateCrossBundle
  cases validateCrossBundleWithReason b <;> simp

private theorem not_eq_true_of_if_error {c : Bool} {msg : String} {rest : Except String Unit}
    (h : (if c = true then Except.error msg else rest) = .ok ()) :
    c = false ∧ rest = .ok () := by
  cases c with
  | true => simp at h
  | false => exact ⟨rfl, h⟩

private theorem checkSubValidators_sound (b : CrossBundle)
    (h : checkSubValidators b = .ok ()) :
    (∀ dt, b.d3dbcTrace = some dt → validateD3dbcToIr dt = true) ∧
    (∀ abt, b.abiTrace = some abt →
      validateRuntimeAbi abt.mode abt.cfg abt.preIr abt.midIr abt.postIr abt.abi
        abt.abiWitness abt.optWitness = true) ∧
    (∀ at', b.airTrace = some at' →
      validateIrToAir at'.mode at'.preIr at'.expIr at'.air at'.witness = true) ∧
    (∀ mt, b.mslTrace = some mt →
      validateIrToMsl mt.mode mt.ir mt.prog = true) ∧
    (∀ lt, b.loweringTrace = some lt →
      validateTbdrLoweringWithReason lt = .ok ()) ∧
    (∀ pct, b.psCoordTrace = some pct →
      validatePsCoordWithReason pct = .ok ()) ∧
    (∀ ft, b.fusionTrace = some ft →
      validateFusionWithReason ft = .ok ()) := by
  unfold checkSubValidators at h
  split at h
  · cases h
  · rename_i h1
    split at h
    · cases h
    · rename_i h2
      split at h
      · cases h
      · rename_i h3
        split at h
        · cases h
        · rename_i h4
          split at h
          · cases h
          · rename_i h5
            split at h
            · cases h
            · rename_i h6
              refine ⟨?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
              · intro dt hd; rw [hd] at h1; dsimp only at h1; unfold validateD3dbcToIr; rw [h1]
              · intro abt ha; rw [ha] at h2; dsimp only at h2; unfold validateRuntimeAbi; rw [h2]
              · intro at' ha; rw [ha] at h3; dsimp only at h3; unfold validateIrToAir; rw [h3]
              · intro mt hm; rw [hm] at h4; dsimp only at h4; unfold validateIrToMsl; rw [h4]
              · intro lt hl; rw [hl] at h5; exact h5
              · intro pct hp; rw [hp] at h6; exact h6
              · intro ft hf; rw [hf] at h; exact h

theorem validateCrossBundle_sound (b : CrossBundle)
    (h : validateCrossBundle b = true) :
    (∀ dt, b.d3dbcTrace = some dt → validateD3dbcToIr dt = true) ∧
    (∀ abt, b.abiTrace = some abt →
      validateRuntimeAbi abt.mode abt.cfg abt.preIr abt.midIr abt.postIr abt.abi
        abt.abiWitness abt.optWitness = true) ∧
    (∀ at', b.airTrace = some at' →
      validateIrToAir at'.mode at'.preIr at'.expIr at'.air at'.witness = true) ∧
    (∀ mt, b.mslTrace = some mt →
      validateIrToMsl mt.mode mt.ir mt.prog = true) ∧
    (∀ lt, b.loweringTrace = some lt →
      validateTbdrLoweringWithReason lt = .ok ()) ∧
    (∀ pct, b.psCoordTrace = some pct →
      validatePsCoordWithReason pct = .ok ()) ∧
    (∀ ft, b.fusionTrace = some ft →
      validateFusionWithReason ft = .ok ()) ∧
    checkTbdrTileBindings b.tbdrCtx b.usageClaim.fusedTilePairs = true := by
  have hOk := (validateCrossBundle_ok_iff b).mp h
  unfold validateCrossBundleWithReason at hOk
  cases hp : primaryIrOf b with
  | none => simp [hp] at hOk
  | some irP =>
    simp only [hp] at hOk
    cases hSub : checkSubValidators b with
    | error e => simp [hSub] at hOk
    | ok _ =>
      simp only [hSub] at hOk
      have hSubs := checkSubValidators_sound b hSub
      unfold validateCrossChecks at hOk
      dsimp only at hOk
      have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
      have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
      have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
      have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
      have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
      have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
      have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
      have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
      have ⟨hTbdrNeg, _⟩ := not_eq_true_of_if_error hOk
      have hTbdr : checkTbdrTileBindings b.tbdrCtx b.usageClaim.fusedTilePairs = true := by
        cases ht : checkTbdrTileBindings b.tbdrCtx b.usageClaim.fusedTilePairs with
        | true => rfl
        | false => rw [ht] at hTbdrNeg; cases hTbdrNeg
      exact ⟨hSubs.1, hSubs.2.1, hSubs.2.2.1, hSubs.2.2.2.1, hSubs.2.2.2.2.1,
             hSubs.2.2.2.2.2.1, hSubs.2.2.2.2.2.2, hTbdr⟩

theorem shader_air_tbdr_fused_sound {α : Type}
    (O : ExtOracle) (hL : LawfulOracle O) (alg : GpuAlgebra α)
    (b : CrossBundle) (sIr : IrModule) (at' : ParsedTrace) (lt : LoweringTrace)
    (env : RuntimeEnv) (m0 : Mem α) (fuelIr : Nat) (obsIr : FinalObs)
    (hVal : validateCrossBundle b = true)
    (hSer : b.serialIr = some sIr)
    (hAir : b.airTrace = some at')
    (hLow : b.loweringTrace = some lt)
    (hFusedValid : irFusedReplacementValid sIr at'.preIr b.usageClaim.fusedTilePairs = true)
    (hContract : TileSample1To1Contract O env b.usageClaim.fusedTilePairs)
    (hEnv : envWellTyped O at'.expIr.toCfg env)
    (hInLen : ∀ iid info, at'.expIr.toCfg.inputs[iid]? = some info →
      (env.inputVal iid).length = info.ty.lanes)
    (hAirInLen : ∀ iid kt lanes dt,
      AirParamRole.input iid kt lanes dt ∈ at'.air.params.toList →
      (env.inputVal iid).length = lanes)
    (hInit : ∀ t a s, m0 t a s = evalSymVal alg (symInitMem lt.initUndef t a s))
    (hSerRun : evalIr O at'.mode sIr env fuelIr = .done obsIr) :
    (∃ fuelAir, evalAir O at'.mode at'.air env fuelAir = .done obsIr) ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).fault = none ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).obs =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).obs ∧
    (∀ t a s, (t, a, s) ∈ lt.liveOut →
      (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).dramMem t a s =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).mem t a s) := by
  let _ := hSer
  have hS := validateCrossBundle_sound b hVal
  have hAirV := hS.2.2.1 at' hAir
  have hLowV := hS.2.2.2.2.1 lt hLow
  have hFusedRun : evalIr O at'.mode at'.preIr env fuelIr = .done obsIr := by
    rw [← evalIr_fused_tile_equiv O at'.mode sIr at'.preIr b.usageClaim.fusedTilePairs env fuelIr
          hFusedValid hContract]
    exact hSerRun
  exact ⟨validateIrToAir_sound O hL at'.mode env at'.preIr at'.expIr at'.air at'.witness
           hEnv hInLen hAirInLen hAirV fuelIr obsIr hFusedRun,
         validateTbdrLowering_zero_faults alg lt m0 hInit hLowV,
         validateTbdrLowering_obs_equiv alg lt m0 hInit hLowV,
         validateTbdrLowering_no_live_store_elision alg lt m0 hInit hLowV⟩

theorem shader_msl_tbdr_fused_sound {α : Type}
    (O : ExtOracle) (hL : LawfulMslOracle O) (alg : GpuAlgebra α)
    (b : CrossBundle) (sIr : IrModule) (abt : ParsedAbiTrace) (mt : ParsedMslTrace)
    (lt : LoweringTrace) (env : RuntimeEnv) (m0 : Mem α)
    (fuelIr fuelMsl : Nat) (obsIr obsMsl : FinalObs)
    (hVal : validateCrossBundle b = true)
    (hSer : b.serialIr = some sIr)
    (hAbi : b.abiTrace = some abt)
    (hMsl : b.mslTrace = some mt)
    (hLow : b.loweringTrace = some lt)
    (hFusedValid : irFusedReplacementValid sIr mt.ir b.usageClaim.fusedTilePairs = true)
    (hContract : TileSample1To1Contract O env b.usageClaim.fusedTilePairs)
    (hInit : ∀ t a s, m0 t a s = evalSymVal alg (symInitMem lt.initUndef t a s))
    (hSerRun : evalIr O mt.mode sIr env fuelIr = .done obsIr)
    (hMslRun : evalMslProgram O mt.mode mt.ir mt.prog env fuelMsl = .done obsMsl) :
    evalIr O mt.mode mt.ir env fuelIr = .done obsIr ∧
    validateMslBindings mt.ir mt.prog.abi = true ∧
    (abt.abi.halfSampleSafeMask &&& fusedTileMaskOf abt.cfg.fusedTilePairs) = 0 ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).fault = none ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).obs =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).obs ∧
    (∀ t a s, (t, a, s) ∈ lt.liveOut →
      (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).dramMem t a s =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).mem t a s) := by
  let _ := hSer
  have hS := validateCrossBundle_sound b hVal
  have hAbiV := hS.2.1 abt hAbi
  have hMslV := hS.2.2.2.1 mt hMsl
  have hLowV := hS.2.2.2.2.1 lt hLow
  have hFusedRun : evalIr O mt.mode mt.ir env fuelIr = .done obsIr := by
    rw [← evalIr_fused_tile_equiv O mt.mode sIr mt.ir b.usageClaim.fusedTilePairs env fuelIr
          hFusedValid hContract]
    exact hSerRun
  have hAbiContract : validateAbiContract abt.cfg abt.postIr abt.abi = true :=
    (validateRuntimeAbi_sound abt.mode abt.cfg abt.preIr abt.midIr abt.postIr
      abt.abi abt.abiWitness abt.optWitness hAbiV).1
  have hDisj := (abiContract_halfSample_disjoint_sound abt.cfg abt.postIr abt.abi hAbiContract).2.2.2
  have hMslSnd := validateIrToMsl_sound O hL mt.mode mt.ir mt.prog env fuelMsl obsMsl hMslV hMslRun
  exact ⟨hFusedRun, hMslSnd.1, hDisj,
         validateTbdrLowering_zero_faults alg lt m0 hInit hLowV,
         validateTbdrLowering_obs_equiv alg lt m0 hInit hLowV,
         validateTbdrLowering_no_live_store_elision alg lt m0 hInit hLowV⟩

theorem shader_d3dbc_air_msl_tbdr_end_to_end_sound {α : Type}
    (O : ExtOracle) (hAirL : LawfulOracle O) (hMslL : LawfulMslOracle O) (alg : GpuAlgebra α)
    (b : CrossBundle) (dt : LowerTrace) (sIr : IrModule)
    (abt : ParsedAbiTrace) (at' : ParsedTrace) (mt : ParsedMslTrace) (lt : LoweringTrace)
    (env : RuntimeEnv) (m0 : Mem α) (fuelIr fuelMsl : Nat) (obsIr obsMsl : FinalObs)
    (hVal : validateCrossBundle b = true)
    (hD3d : b.d3dbcTrace = some dt)
    (hSer : b.serialIr = some sIr)
    (hAbi : b.abiTrace = some abt)
    (hAir : b.airTrace = some at')
    (hMsl : b.mslTrace = some mt)
    (hLow : b.loweringTrace = some lt)
    (hFusedAir : irFusedReplacementValid sIr at'.preIr b.usageClaim.fusedTilePairs = true)
    (hFusedMsl : irFusedReplacementValid sIr mt.ir b.usageClaim.fusedTilePairs = true)
    (hContract : TileSample1To1Contract O env b.usageClaim.fusedTilePairs)
    (hEnv : envWellTyped O at'.expIr.toCfg env)
    (hInLen : ∀ iid info, at'.expIr.toCfg.inputs[iid]? = some info →
      (env.inputVal iid).length = info.ty.lanes)
    (hAirInLen : ∀ iid kt lanes dt',
      AirParamRole.input iid kt lanes dt' ∈ at'.air.params.toList →
      (env.inputVal iid).length = lanes)
    (hInit : ∀ t a s, m0 t a s = evalSymVal alg (symInitMem lt.initUndef t a s))
    (hSerAirRun : evalIr O at'.mode sIr env fuelIr = .done obsIr)
    (hSerMslRun : evalIr O mt.mode sIr env fuelIr = .done obsIr)
    (hMslRun : evalMslProgram O mt.mode mt.ir mt.prog env fuelMsl = .done obsMsl) :
    (∃ dec, decodeD3dbcWords dt.rawWords = .ok dec ∧
            inlineD3dbcSubroutines dec = .ok dt.cppDecoded) ∧
    (∃ fuelAir, evalAir O at'.mode at'.air env fuelAir = .done obsIr) ∧
    validateMslBindings mt.ir mt.prog.abi = true ∧
    (abt.abi.halfSampleSafeMask &&& fusedTileMaskOf abt.cfg.fusedTilePairs) = 0 ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).fault = none ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).obs =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).obs ∧
    (∀ t a s, (t, a, s) ∈ lt.liveOut →
      (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).dramMem t a s =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).mem t a s) := by
  have hS := validateCrossBundle_sound b hVal
  have hD3dSnd := validateD3dbcToIr_sound dt (hS.1 dt hD3d)
  have hAirSnd := shader_air_tbdr_fused_sound O hAirL alg b sIr at' lt env m0 fuelIr obsIr
    hVal hSer hAir hLow hFusedAir hContract hEnv hInLen hAirInLen hInit hSerAirRun
  have hMslSnd := shader_msl_tbdr_fused_sound O hMslL alg b sIr abt mt lt env m0
    fuelIr fuelMsl obsIr obsMsl hVal hSer hAbi hMsl hLow hFusedMsl hContract hInit hSerMslRun hMslRun
  exact ⟨hD3dSnd.1, hAirSnd.1, hMslSnd.2.1, hMslSnd.2.2.1,
         hAirSnd.2.1, hAirSnd.2.2.1, hAirSnd.2.2.2⟩

end Dxmt9CrossValidator