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
    sIr.extraVsPosField = fIr.extraVsPosField ∧
    sIr.extraFsColorField = fIr.extraFsColorField ∧
    sIr.outFieldCount = fIr.outFieldCount ∧
    irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true ∧
    ∃ f2s, verifyFusedMap sIr fIr fusedPairs f2s = true := by
  unfold irFusedReplacementValid at hValid
  obtain ⟨h, hMap⟩ := and_true_inv hValid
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
  obtain ⟨h, hDf⟩ := and_true_inv h
  obtain ⟨h, hSc⟩ := and_true_inv h
  obtain ⟨h, hOut⟩ := and_true_inv h
  obtain ⟨h, hIn⟩ := and_true_inv h
  obtain ⟨h, _hMin⟩ := and_true_inv h
  obtain ⟨hVs, _hMaj⟩ := and_true_inv h
  have hCfg : fIr.toCfg = { sIr.toCfg with samplers := fIr.samplers } := by
    unfold IrModule.toCfg
    simp only [eqB_true hVs, eqB_true hIn, eqB_true hOut,
               eqB_true hSc, eqB_true hDf, eqB_true hMc,
               eqB_true hRtc, eqB_true hUdb, eqB_true hUci,
               eqB_true hRbp, eqB_true hVds, eqB_true hVss]
  have hExists : ∃ f2s, verifyFusedMap sIr fIr fusedPairs f2s = true := by
    cases hf : findFusedMap sIr fIr fusedPairs with
    | none => rw [hf] at hMap; cases hMap
    | some f2s => rw [hf] at hMap; exact ⟨f2s, hMap⟩
  exact ⟨hCfg, eqB_true hEvp, eqB_true hEfc, eqB_true hOfc, hSamp, hExists⟩

private theorem evalIrSampleVal_fused_tile_equiv_any_kind (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (outScalar : ScalarType) (sid : Nat)
    (kindS kindF : SampleKind)
    (cS cF : VecVal) (bS bF dxS dxF dyS dyF : Option VecVal) (projS projF flipS flipF : Bool)
    (sdS sdF : IrSamplerInfo)
    (hS : sIr.samplers[sid]? = some sdS) (hF : fIr.samplers[sid]? = some sdF)
    (hSlot : ∃ k, sdS.fusedTileSlot = none ∧ sdF.fusedTileSlot = some k ∧
      (sdS.index, k) ∈ fusedPairs)
    (hSamp : irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true)
    (hContract : TileSample1To1Contract O env fusedPairs)
    (hNs : kindS ≠ .fetch4) (_hNf : kindF ≠ .fetch4) (hNotF16 : outScalar ≠ .float16) :
    evalIrSampleVal O mm sIr.toCfg env outScalar sid kindS cS bS dxS dyS projS flipS =
    evalIrSampleVal O mm fIr.toCfg env outScalar sid kindF cF bF dxF dyF projF flipF := by
  obtain ⟨k, hSF, hFF, hMem⟩ := hSlot
  have hCompat := getElem_compat_of_all hSamp sid
  rw [hS, hF] at hCompat
  dsimp only at hCompat
  unfold irFusedSamplerCompat at hCompat
  obtain ⟨h0, hSlotB⟩ := and_true_inv hCompat
  obtain ⟨h0, hHfB⟩ := and_true_inv h0
  obtain ⟨h0, hShB⟩ := and_true_inv h0
  obtain ⟨h0, hDB⟩ := and_true_inv h0
  obtain ⟨_hIdxB, _hTyB⟩ := and_true_inv h0
  rw [hSF, hFF] at hSlotB
  have hNeOpt : (Option.none : Option Nat) ≠ Option.some k := by intro hc; cases hc
  rw [show eqB (Option.none : Option Nat) (Option.some k) = false from decide_eq_false hNeOpt,
      Bool.false_or] at hSlotB
  obtain ⟨h0, hHfNot⟩ := and_true_inv hSlotB
  obtain ⟨h0, hShNot⟩ := and_true_inv h0
  obtain ⟨h0, hDNot⟩ := and_true_inv h0
  obtain ⟨_, hTwoDB⟩ := and_true_inv h0
  have hTwoD : sdS.texType = .twoD := eqB_true hTwoDB
  have hDFalse : sdS.isDepth = false := by cases hdx : sdS.isDepth <;> simp_all
  have hShFalse : sdS.isShadow = false := by cases hsx : sdS.isShadow <;> simp_all
  have hHfFalse : sdS.isHalf = false := by cases hhx : sdS.isHalf <;> simp_all
  have hFetch4B : (kindS == SampleKind.fetch4) = false := by
    cases kindS with
    | fetch4 => exact absurd rfl hNs
    | plain | bias | lod | project | grad => rfl
  have hF16B : (outScalar == ScalarType.float16) = false := by
    cases outScalar with
    | float16 => exact absurd rfl hNotF16
    | void | bool | int32 | uint32 | float32 => rfl
  unfold evalIrSampleVal
  dsimp only [IrModule.toCfg]
  simp only [hS, hF, hSF, hFF, hTwoD, hDFalse, hShFalse, hHfFalse, hFetch4B, hF16B,
             Bool.false_and, Bool.false_eq_true, ↓reduceIte]
  cases kindS with
  | fetch4 => exact absurd rfl hNs
  | grad | plain | bias | lod | project =>
    exact hContract sdS.index k _ hMem rfl rfl rfl rfl rfl (by intro hc; cases hc)

private def StatesRel (f2s : Array (Option Nat)) (stS stF : IrExecState) : Prop :=
  stS.scratches = stF.scratches ∧
  stS.outputs = stF.outputs ∧
  stS.discarded = stF.discarded ∧
  ∀ fId sId, remapVal f2s fId = some sId → stS.vals sId = stF.vals fId

private theorem list_nodup_filterMap_idx_inj :
    ∀ (xs : List (Option Nat)) (s : Nat),
      listNodupB (xs.filterMap id) = true →
      ∀ i j (hi : i < xs.length) (hj : j < xs.length),
        xs[i] = some s → xs[j] = some s → i = j
  | [], _, _, _, _, hi, _, _, _ => by cases hi
  | none :: rest, s, hn, 0, _, _, _, hxi, _ => by cases hxi
  | none :: rest, s, hn, _ + 1, 0, _, _, _, hxj => by cases hxj
  | none :: rest, s, hn, i' + 1, j' + 1, hi, hj, hxi, hxj =>
    congrArg Nat.succ (list_nodup_filterMap_idx_inj rest s hn i' j'
      (Nat.lt_of_succ_lt_succ hi) (Nat.lt_of_succ_lt_succ hj) hxi hxj)
  | some v :: rest, s, hn, i, j, hi, hj, hxi, hxj => by
    simp only [List.filterMap_cons, id_eq] at hn
    have hParts := and_true_inv hn
    have hNotMem : v ∉ rest.filterMap id := by
      intro hM; rw [List.contains_iff_mem.mpr hM] at hParts; cases hParts.1
    cases i with
    | zero =>
      cases j with
      | zero => rfl
      | succ j' =>
        simp only [List.getElem_cons_zero] at hxi
        have hv : v = s := Option.some.inj hxi
        have hj' : j' < rest.length := Nat.lt_of_succ_lt_succ hj
        have hIn : v ∈ rest.filterMap id :=
          List.mem_filterMap.mpr ⟨rest[j']'hj', List.getElem_mem hj', by
            show id (rest[j']'hj') = some v
            simpa [hv] using hxj⟩
        exact absurd hIn hNotMem
    | succ i' =>
      cases j with
      | zero =>
        simp only [List.getElem_cons_zero] at hxj
        have hv : v = s := Option.some.inj hxj
        have hi' : i' < rest.length := Nat.lt_of_succ_lt_succ hi
        have hIn : v ∈ rest.filterMap id :=
          List.mem_filterMap.mpr ⟨rest[i']'hi', List.getElem_mem hi', by
            show id (rest[i']'hi') = some v
            simpa [hv] using hxi⟩
        exact absurd hIn hNotMem
      | succ j' =>
        exact congrArg Nat.succ (list_nodup_filterMap_idx_inj rest s hParts.2 i' j'
          (Nat.lt_of_succ_lt_succ hi) (Nat.lt_of_succ_lt_succ hj) hxi hxj)

private theorem map_injective_of_nodup {f2s : Array (Option Nat)}
    (hNodup : listNodupB (f2s.toList.filterMap id) = true)
    {f1 f2 s : Nat}
    (h1 : remapVal f2s f1 = some s) (h2 : remapVal f2s f2 = some s) :
    f1 = f2 := by
  by_cases hEq : f1 = f2
  · exact hEq
  · exfalso
    have hNe : f1 ≠ f2 := hEq
    unfold remapVal at h1 h2
    cases hf1 : f2s[f1]? with
    | none => rw [hf1] at h1; cases h1
    | some o1 =>
      cases o1 with
      | none => rw [hf1] at h1; cases h1
      | some s1 =>
        rw [hf1] at h1; injection h1 with hs1; subst hs1
        cases hf2 : f2s[f2]? with
        | none => rw [hf2] at h2; cases h2
        | some o2 =>
          cases o2 with
          | none => rw [hf2] at h2; cases h2
          | some s2 =>
            rw [hf2] at h2; injection h2 with hs2; subst hs2
            have hLt1 : f1 < f2s.size := by
              by_cases hg : f1 < f2s.size
              · exact hg
              · rw [Array.getElem?_eq_none (Nat.le_of_not_lt hg)] at hf1; cases hf1
            have hLt2 : f2 < f2s.size := by
              by_cases hg : f2 < f2s.size
              · exact hg
              · rw [Array.getElem?_eq_none (Nat.le_of_not_lt hg)] at hf2; cases hf2
            rw [Array.getElem?_eq_getElem hLt1] at hf1
            rw [Array.getElem?_eq_getElem hLt2] at hf2
            have h1' : f2s.toList[f1]'(by simpa using hLt1) = some s2 := by
              simpa [Array.getElem_toList] using Option.some.inj hf1
            have h2' : f2s.toList[f2]'(by simpa using hLt2) = some s2 := by
              simpa [Array.getElem_toList] using Option.some.inj hf2
            exact hNe (list_nodup_filterMap_idx_inj f2s.toList s2 hNodup f1 f2
              (by simpa using hLt1) (by simpa using hLt2) h1' h2')

private theorem statesRel_setVal_unmapped {f2s : Array (Option Nat)} {stS stF : IrExecState}
    {sRes : Nat} {val : VecVal}
    (hRel : StatesRel f2s stS stF)
    (hUnmapped : f2s.toList.contains (some sRes) = false) :
    StatesRel f2s { stS with vals := setVal stS.vals sRes val } stF := by
  refine ⟨hRel.1, hRel.2.1, hRel.2.2.1, ?_⟩
  intro fId sId hM
  have hNe : sId ≠ sRes := by
    intro hEq; subst hEq
    unfold remapVal at hM
    cases hf : f2s[fId]? with
    | none => rw [hf] at hM; cases hM
    | some o =>
      rw [hf] at hM
      cases o with
      | none => cases hM
      | some s' =>
        injection hM with hs'
        have hMem : some s' ∈ f2s.toList := Array.mem_toList_iff.mpr (Array.mem_of_getElem? hf)
        rw [hs'] at hMem
        rw [List.contains_iff_mem.mpr hMem] at hUnmapped
        cases hUnmapped
  simp only [setVal, show (sId == sRes) = false from by simp [beq_eq_false_iff_ne, hNe],
             Bool.false_eq_true, ↓reduceIte]
  exact hRel.2.2.2 fId sId hM

private theorem statesRel_setVal_matched {f2s : Array (Option Nat)} {stS stF : IrExecState}
    {sRes fRes : Nat} {val : VecVal}
    (hRel : StatesRel f2s stS stF)
    (hNodup : listNodupB (f2s.toList.filterMap id) = true)
    (hMapped : remapVal f2s fRes = some sRes) :
    StatesRel f2s { stS with vals := setVal stS.vals sRes val }
                  { stF with vals := setVal stF.vals fRes val } := by
  refine ⟨hRel.1, hRel.2.1, hRel.2.2.1, ?_⟩
  intro fId sId hM
  by_cases hFeq : fId = fRes
  · subst hFeq
    rw [hMapped] at hM; injection hM with hSeq; subst hSeq
    simp [setVal]
  · have hSne : sId ≠ sRes := by
      intro hSeq; subst hSeq
      exact hFeq (map_injective_of_nodup hNodup hM hMapped)
    simp only [setVal,
               show (sId == sRes) = false from by simp [beq_eq_false_iff_ne, hSne],
               show (fId == fRes) = false from by simp [beq_eq_false_iff_ne, hFeq],
               Bool.false_eq_true, ↓reduceIte]
    exact hRel.2.2.2 fId sId hM

private theorem evalIrInst_pure_skip_preserves_rel (O : ExtOracle) (mm : MathMode)
    (sIr : IrModule) (env : RuntimeEnv) (prevBb : Nat)
    (f2s : Array (Option Nat)) (stS stF : IrExecState) (sIdx : Nat) (sInst : IrInst)
    (hRel : StatesRel f2s stS stF)
    (hSi : sIr.insts[sIdx]? = some sInst)
    (hSkip : sInst.dead = true ∨
      (isPureValuePayload sInst.payload = true ∧ f2s.toList.contains (some sInst.result) = false)) :
    StatesRel f2s (evalIrInst O mm sIr env prevBb stS sIdx) stF := by
  unfold evalIrInst
  rw [hSi]
  rcases hSkip with hDead | ⟨hPure, hUnm⟩
  · simp [hDead]; exact hRel
  · by_cases hD : sInst.dead = true
    · simp [hD]; exact hRel
    · have hL : sInst.dead = false := Bool.eq_false_iff.mpr hD
      simp only [hL, Bool.false_eq_true, ↓reduceIte]
      have hPureSkip : ∀ (v : Option VecVal),
          StatesRel f2s (match v with
            | some outV => { stS with vals := setVal stS.vals sInst.result outV }
            | none => stS) stF := by
        intro v; cases v with
        | none => exact hRel
        | some outV => exact statesRel_setVal_unmapped hRel hUnm
      cases hPay : sInst.payload with
      | phi incoming =>
        dsimp only
        cases incoming.find? (fun e => e.1 == prevBb) with
        | none => exact hRel
        | some _ => exact statesRel_setVal_unmapped hRel hUnm
      | storeScratch _ _ _ _ | discard _ | storeOutput _ _ =>
        rw [hPay] at hPure; cases hPure
      | _ =>
        dsimp only
        unfold evalIrInstNonPhi
        cases hPay2 : sInst.payload with
        | storeScratch _ _ _ _ | discard _ | storeOutput _ _ =>
          rw [hPay2] at hPure; cases hPure
        | constFloat _ | constFloat4 _ _ _ _ | constInt _ | constUInt _ | constBool _
        | loadInput _ | loadConstFloat _ _ | loadConstInt _ | loadConstBool _
        | loadScratch _ _ | unaryOp _ _ | binaryOp _ _ _ | ternaryOp _ _ _ _
        | swizzle _ _ _ _ _ _ | extractLane _ _ | constructVec _ _ _ _ _
        | writeMaskMerge _ _ _ | sampleTex _ _ _ _ _ _ _ _ | loadRuntimeUniform _ _ _
        | loadFunctionConstant _ | loadVertexStream _ _ _ _ _ | phi _ =>
          dsimp only
          first | exact hRel | exact statesRel_setVal_unmapped hRel hUnm | exact hPureSkip _

private theorem tyOf_match_of_remap {sIr fIr : IrModule} {f2s : Array (Option Nat)}
    (hTys : ∀ fId sId, remapVal f2s fId = some sId →
      (sIr.insts[sId]?.map (·.ty)) = (fIr.insts[fId]?.map (·.ty)))
    {fId sId : Nat} (hM : remapVal f2s fId = some sId) :
    sIr.insts[sId]?.map (·.ty) = fIr.insts[fId]?.map (·.ty) :=
  hTys fId sId hM

private theorem statesRel_match_some_matched {f2s : Array (Option Nat)} {stS stF : IrExecState}
    {sRes fRes : Nat} {v : Option VecVal}
    (hRel : StatesRel f2s stS stF)
    (hNodup : listNodupB (f2s.toList.filterMap id) = true)
    (hMapped : remapVal f2s fRes = some sRes) :
    StatesRel f2s
      (match v with | some outV => { stS with vals := setVal stS.vals sRes outV } | none => stS)
      (match v with | some outV => { stF with vals := setVal stF.vals fRes outV } | none => stF) := by
  cases v with
  | none => exact hRel
  | some outV => exact statesRel_setVal_matched hRel hNodup hMapped

private theorem evalIrSampleVal_eq_of_sampler_eq (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (env : RuntimeEnv) (sc : ScalarType) (sid : Nat) (kind : SampleKind)
    (c : VecVal) (b dx dy : Option VecVal) (proj flip2D : Bool)
    (hSameSd : sIr.samplers[sid]? = fIr.samplers[sid]?) :
    evalIrSampleVal O mm sIr.toCfg env sc sid kind c b dx dy proj flip2D =
    evalIrSampleVal O mm fIr.toCfg env sc sid kind c b dx dy proj flip2D := by
  unfold evalIrSampleVal; dsimp only [IrModule.toCfg]; rw [hSameSd]

private theorem evalIrInstNonPhi_canonical_fused_rel (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (f2s : Array (Option Nat)) (env : RuntimeEnv) (stS stF : IrExecState)
    (sIdx fIdx : Nat) (sInst fInst : IrInst)
    (hRel : StatesRel f2s stS stF)
    (hNodup : listNodupB (f2s.toList.filterMap id) = true)
    (hSamp : irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true)
    (hContract : TileSample1To1Contract O env fusedPairs)
    (hSr : sInst.result = sIdx) (hFr : fInst.result = fIdx)
    (hMapped : remapVal f2s fIdx = some sIdx)
    (hTyEq : sInst.ty = fInst.ty)
    (hCan : isCanonicalFusedSample fusedPairs sIr.samplers fIr.samplers sInst.ty fInst.ty
      sInst.payload fInst.payload = true) :
    StatesRel f2s
      (evalIrInstNonPhi O mm sIr.toCfg (fun j => sIr.insts[j]?.map (·.ty)) env stS sInst)
      (evalIrInstNonPhi O mm fIr.toCfg (fun j => fIr.insts[j]?.map (·.ty)) env stF fInst) := by
  cases sInst with | mk sRes sTy sDead sPay =>
  cases fInst with | mk fRes fTy fDead fPay =>
  dsimp only at hSr hFr hTyEq hCan ⊢
  subst hSr; subst hFr; subst hTyEq
  unfold isCanonicalFusedSample at hCan
  cases sPay with
  | sampleTex sidS kindS cS bS dxS dyS projS flipS =>
    cases fPay with
    | sampleTex sidF kindF cF bF dxF dyF projF flipF =>
      dsimp only at hCan
      obtain ⟨hSid, hRest⟩ := and_true_inv hCan
      have hSidEq := eqB_true hSid; subst hSidEq
      cases hS : sIr.samplers[sidS]? with
      | none => rw [hS] at hRest; cases hRest
      | some sdS =>
        cases hF : fIr.samplers[sidS]? with
        | none => rw [hS, hF] at hRest; cases hRest
        | some sdF =>
          rw [hS, hF] at hRest
          dsimp only at hRest
          cases hSF : sdS.fusedTileSlot with
          | some _ => rw [hSF] at hRest; cases hRest
          | none =>
            cases hFF : sdF.fusedTileSlot with
            | none => rw [hSF, hFF] at hRest; cases hRest
            | some k =>
              rw [hSF, hFF] at hRest
              dsimp only at hRest
              obtain ⟨h0, hNotF16F⟩ := and_true_inv hRest
              obtain ⟨h0, _hNotF16S⟩ := and_true_inv h0
              obtain ⟨h0, hNf⟩ := and_true_inv h0
              obtain ⟨hMemB, hNs⟩ := and_true_inv h0
              have hNs' : kindS ≠ .fetch4 := eqB_false (by simpa using hNs)
              have hNf' : kindF ≠ .fetch4 := eqB_false (by simpa using hNf)
              have hNotF16' : sTy.scalar ≠ .float16 := eqB_false (by simpa using hNotF16F)
              unfold evalIrInstNonPhi; dsimp only
              rw [evalIrSampleVal_fused_tile_equiv_any_kind O mm sIr fIr fusedPairs env
                    sTy.scalar sidS kindS kindF _ _ _ _ _ _ _ _ projS projF flipS flipF
                    sdS sdF hS hF ⟨k, hSF, hFF, List.contains_iff_mem.mp hMemB⟩
                    hSamp hContract hNs' hNf' hNotF16']
              exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hCan
  | _ => cases hCan

private theorem evalIrInstNonPhi_matched_rel (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (f2s : Array (Option Nat)) (env : RuntimeEnv) (stS stF : IrExecState)
    (sIdx fIdx : Nat) (sInst fInst : IrInst)
    (hRel : StatesRel f2s stS stF)
    (hNodup : listNodupB (f2s.toList.filterMap id) = true)
    (hCfg : fIr.toCfg = { sIr.toCfg with samplers := fIr.samplers })
    (hSamp : irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true)
    (hTys : ∀ fId sId, remapVal f2s fId = some sId →
      (sIr.insts[sId]?.map (·.ty)) = (fIr.insts[fId]?.map (·.ty)))
    (hSr : sInst.result = sIdx) (hFr : fInst.result = fIdx)
    (hMapped : remapVal f2s fIdx = some sIdx)
    (hTyEq : sInst.ty = fInst.ty)
    (hPm : payloadFusedMatch f2s sInst.payload fInst.payload = true)
    (hSampEq : (match fInst.payload with
       | .sampleTex sid _ _ _ _ _ _ _ _ _ =>
         match sIr.samplers[sid]?, fIr.samplers[sid]? with
         | some sdS, some sdF => eqB sdS.fusedTileSlot sdF.fusedTileSlot
         | _, _ => false
       | _ => true) = true) :
    StatesRel f2s
      (evalIrInstNonPhi O mm sIr.toCfg (fun j => sIr.insts[j]?.map (·.ty)) env stS sInst)
      (evalIrInstNonPhi O mm fIr.toCfg (fun j => fIr.insts[j]?.map (·.ty)) env stF fInst) := by
  have hOptRw : ∀ (sO fO : Option Nat) (gS gF : Nat → VecVal),
      optValMatches f2s sO fO = true →
      (∀ f s, remapVal f2s f = some s → gS s = gF f) →
      Option.map gS sO = Option.map gF fO := by
    intro sO fO gS gF hO hG
    cases sO with
    | none => cases fO <;> simp [optValMatches] at hO ⊢
    | some a =>
      cases fO with
      | none => simp [optValMatches] at hO
      | some b =>
        simp only [optValMatches] at hO
        simp only [Option.map_some, hG b a (eqB_true hO)]
  have hCfgFields : fIr.toCfg.isVs = sIr.toCfg.isVs ∧
      fIr.toCfg.inputs = sIr.toCfg.inputs ∧
      fIr.toCfg.outputs = sIr.toCfg.outputs ∧
      fIr.toCfg.scratchCounts = sIr.toCfg.scratchCounts ∧
      fIr.toCfg.defFloats = sIr.toCfg.defFloats ∧
      fIr.toCfg.maxConstIdx = sIr.toCfg.maxConstIdx ∧
      fIr.toCfg.hasRuntimeConstWrites = sIr.toCfg.hasRuntimeConstWrites ∧
      fIr.toCfg.useDirectBanks = sIr.toCfg.useDirectBanks ∧
      fIr.toCfg.useCompactInt = sIr.toCfg.useCompactInt ∧
      fIr.toCfg.isRawBufferPull = sIr.toCfg.isRawBufferPull ∧
      fIr.toCfg.vertexDefaultStride = sIr.toCfg.vertexDefaultStride ∧
      fIr.toCfg.vertexStreamStrides = sIr.toCfg.vertexStreamStrides := by
    rw [hCfg]; exact ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩
  cases sInst with | mk sRes sTy sDead sPay =>
  cases fInst with | mk fRes fTy fDead fPay =>
  dsimp only at hSr hFr hTyEq hPm hSampEq ⊢
  subst hSr; subst hFr; subst hTyEq
  unfold payloadFusedMatch at hPm
  cases sPay with
  | constFloat sA =>
    cases fPay with
    | constFloat fA =>
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hPm]
      cases (sTy.scalar == .float16) <;> simp only [Bool.false_eq_true, ↓reduceIte] <;>
        exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | constFloat4 s0 s1 s2 s3 =>
    cases fPay with
    | constFloat4 f0 f1 f2 f3 =>
      simp only [Bool.and_eq_true] at hPm
      obtain ⟨⟨⟨h0, h1⟩, h2⟩, h3⟩ := hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true h0, eqB_true h1, eqB_true h2, eqB_true h3]
      cases (sTy.scalar == .float16) <;> simp only [Bool.false_eq_true, ↓reduceIte] <;>
        exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | constInt sA =>
    cases fPay with
    | constInt fA =>
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hPm]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | constUInt sA =>
    cases fPay with
    | constUInt fA =>
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hPm]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | constBool sA =>
    cases fPay with
    | constBool fA =>
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hPm]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | loadInput sI =>
    cases fPay with
    | loadInput fI =>
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hPm, hCfg]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | loadConstFloat sI sR =>
    cases fPay with
    | loadConstFloat fI fR =>
      obtain ⟨hI, hR⟩ := and_true_inv hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hI, hCfgFields.2.2.2.2.1, hCfgFields.2.2.2.2.2.1,
          hCfgFields.2.2.2.2.2.2.1, hCfgFields.2.2.2.2.2.2.2.1]
      cases sR with
      | none =>
        cases fR with
        | none => exact statesRel_match_some_matched hRel hNodup hMapped
        | some _ => cases hR
      | some sId =>
        cases fR with
        | none => cases hR
        | some fId =>
          simp only [optValMatches] at hR
          dsimp only
          rw [hRel.2.2.2 _ _ (eqB_true hR)]
          exact statesRel_match_some_matched hRel hNodup hMapped
    | _ => cases hPm
  | loadConstInt sI =>
    cases fPay with
    | loadConstInt fI =>
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hPm, hCfgFields.1, hCfgFields.2.2.2.2.2.2.2.2.1]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | loadConstBool sI =>
    cases fPay with
    | loadConstBool fI =>
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hPm, hCfgFields.1]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | loadScratch sS sI =>
    cases fPay with
    | loadScratch fS fI =>
      obtain ⟨hS, hI⟩ := and_true_inv hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hS, hCfgFields.2.2.2.1, hRel.1, hRel.2.2.2 _ _ (eqB_true hI)]
      cases (stF.vals fI).getD 0 .vUndef <;> dsimp only
        <;> exact ⟨rfl, hRel.2.1, hRel.2.2.1, (statesRel_setVal_matched hRel hNodup hMapped).2.2.2⟩
    | _ => cases hPm
  | storeScratch sS sI sV sM =>
    cases fPay with
    | storeScratch fS fI fV fM =>
      simp only [Bool.and_eq_true] at hPm
      obtain ⟨⟨⟨hS, hI⟩, hV⟩, hM⟩ := hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hS, eqB_true hM, hCfgFields.2.2.2.1, hRel.1,
          hRel.2.2.2 _ _ (eqB_true hI), hTys _ _ (eqB_true hV), hRel.2.2.2 _ _ (eqB_true hV)]
      by_cases hm : (fM == 0) = true
      · simp only [hm, ↓reduceIte]; exact hRel
      · simp only [hm, Bool.false_eq_true, ↓reduceIte]
        cases (stF.vals fI).getD 0 .vUndef with
        | vI32 iw => exact ⟨rfl, hRel.2.1, hRel.2.2.1, hRel.2.2.2⟩
        | _ => exact hRel
    | _ => cases hPm
  | unaryOp sO sX =>
    cases fPay with
    | unaryOp fO fX =>
      obtain ⟨hO, hX⟩ := and_true_inv hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hO, hTys _ _ (eqB_true hX), hRel.2.2.2 _ _ (eqB_true hX)]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | binaryOp sO sL sR =>
    cases fPay with
    | binaryOp fO fL fR =>
      simp only [Bool.and_eq_true] at hPm
      obtain ⟨⟨hO, hL⟩, hR⟩ := hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hO, hTys _ _ (eqB_true hL), hTys _ _ (eqB_true hR),
          hRel.2.2.2 _ _ (eqB_true hL), hRel.2.2.2 _ _ (eqB_true hR)]
      exact statesRel_match_some_matched hRel hNodup hMapped
    | _ => cases hPm
  | ternaryOp sO sA sB sC =>
    cases fPay with
    | ternaryOp fO fA fB fC =>
      simp only [Bool.and_eq_true] at hPm
      obtain ⟨⟨⟨hO, hA⟩, hB⟩, hC⟩ := hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hO, hTys _ _ (eqB_true hA), hTys _ _ (eqB_true hB), hTys _ _ (eqB_true hC),
          hRel.2.2.2 _ _ (eqB_true hA), hRel.2.2.2 _ _ (eqB_true hB), hRel.2.2.2 _ _ (eqB_true hC)]
      exact statesRel_match_some_matched hRel hNodup hMapped
    | _ => cases hPm
  | swizzle sX s0 s1 s2 s3 sN =>
    cases fPay with
    | swizzle fX f0 f1 f2 f3 fN =>
      simp only [Bool.and_eq_true] at hPm
      obtain ⟨⟨⟨⟨⟨hX, h0'⟩, h1⟩, h2⟩, h3⟩, hN⟩ := hPm
      unfold evalIrInstNonPhi; dsimp only
      simp only [eqB_true h0', eqB_true h1, eqB_true h2, eqB_true h3, eqB_true hN,
        hTys _ _ (eqB_true hX), hRel.2.2.2 _ _ (eqB_true hX)]
      exact statesRel_match_some_matched hRel hNodup hMapped
    | _ => cases hPm
  | extractLane sX sL =>
    cases fPay with
    | extractLane fX fL =>
      obtain ⟨hX, hL⟩ := and_true_inv hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hL, hTys _ _ (eqB_true hX), hRel.2.2.2 _ _ (eqB_true hX)]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | constructVec s0 s1 s2 s3 sN =>
    cases fPay with
    | constructVec f0 f1 f2 f3 fN =>
      simp only [Bool.and_eq_true] at hPm
      obtain ⟨⟨⟨⟨hN, h0'⟩, h1⟩, h2⟩, h3⟩ := hPm
      have hm0 : fN ≠ 0 → remapVal f2s f0 = some s0 := by
        intro hn
        rw [show (fN == 0) = false from by simp [beq_eq_false_iff_ne, hn], Bool.false_or] at h0'
        exact eqB_true h0'
      have hm1 : fN > 1 → remapVal f2s f1 = some s1 := by
        intro hn
        rw [show (decide (fN ≤ 1)) = false from decide_eq_false (by omega), Bool.false_or] at h1
        exact eqB_true h1
      have hm2 : fN > 2 → remapVal f2s f2 = some s2 := by
        intro hn
        rw [show (decide (fN ≤ 2)) = false from decide_eq_false (by omega), Bool.false_or] at h2
        exact eqB_true h2
      have hm3 : fN > 3 → remapVal f2s f3 = some s3 := by
        intro hn
        rw [show (decide (fN ≤ 3)) = false from decide_eq_false (by omega), Bool.false_or] at h3
        exact eqB_true h3
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hN]
      cases fN with
      | zero =>
        dsimp only [List.take, List.map]
        exact statesRel_setVal_matched hRel hNodup hMapped
      | succ n0 =>
        cases n0 with
        | zero =>
          dsimp only [List.take, List.map]
          have h0 := hm0 (by omega)
          rw [hTys _ _ h0, hRel.2.2.2 _ _ h0]
          exact statesRel_setVal_matched hRel hNodup hMapped
        | succ n1 =>
          cases n1 with
          | zero =>
            dsimp only [List.take, List.map]
            have h0 := hm0 (by omega); have h1' := hm1 (by omega)
            rw [hTys _ _ h0, hRel.2.2.2 _ _ h0, hTys _ _ h1', hRel.2.2.2 _ _ h1']
            exact statesRel_setVal_matched hRel hNodup hMapped
          | succ n2 =>
            cases n2 with
            | zero =>
              dsimp only [List.take, List.map]
              have h0 := hm0 (by omega); have h1' := hm1 (by omega); have h2' := hm2 (by omega)
              rw [hTys _ _ h0, hRel.2.2.2 _ _ h0, hTys _ _ h1', hRel.2.2.2 _ _ h1',
                  hTys _ _ h2', hRel.2.2.2 _ _ h2']
              exact statesRel_setVal_matched hRel hNodup hMapped
            | succ n3 =>
              simp only [List.take, List.take_nil, List.map]
              have h0 := hm0 (by omega); have h1' := hm1 (by omega)
              have h2' := hm2 (by omega); have h3' := hm3 (by omega)
              rw [hTys _ _ h0, hRel.2.2.2 _ _ h0, hTys _ _ h1', hRel.2.2.2 _ _ h1',
                  hTys _ _ h2', hRel.2.2.2 _ _ h2', hTys _ _ h3', hRel.2.2.2 _ _ h3']
              exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | writeMaskMerge sB sV sM =>
    cases fPay with
    | writeMaskMerge fB fV fM =>
      simp only [Bool.and_eq_true] at hPm
      obtain ⟨⟨hB, hV⟩, hM⟩ := hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hM, hTys _ _ (eqB_true hB), hTys _ _ (eqB_true hV),
          hRel.2.2.2 _ _ (eqB_true hB), hRel.2.2.2 _ _ (eqB_true hV)]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | sampleTex sSid sK sC sB sDx sDy sPr sFl sAp sBd =>
    cases fPay with
    | sampleTex fSid fK fC fB fDx fDy fPr fFl fAp fBd =>
      simp only [Bool.and_eq_true] at hPm
      obtain ⟨⟨⟨⟨⟨⟨⟨⟨⟨hSid, hK⟩, hC⟩, hB⟩, hDx⟩, hDy⟩, hPr⟩, hFl⟩, hAp⟩, hBd⟩ := hPm
      dsimp only at hSampEq
      have hSameSd : sIr.samplers[fSid]? = fIr.samplers[fSid]? := by
        have hCompat := getElem_compat_of_all hSamp fSid
        cases hS' : sIr.samplers[fSid]? with
        | none =>
          cases hF' : fIr.samplers[fSid]? with
          | none => rfl
          | some _ => rw [hS', hF'] at hCompat; cases hCompat
        | some sdS =>
          cases hF' : fIr.samplers[fSid]? with
          | none => rw [hS', hF'] at hCompat; cases hCompat
          | some sdF =>
            rw [hS', hF'] at hCompat hSampEq
            dsimp only at hCompat hSampEq
            have hSlotEq := eqB_true hSampEq
            unfold irFusedSamplerCompat at hCompat
            obtain ⟨h0', _⟩ := and_true_inv hCompat
            obtain ⟨h0', hHf⟩ := and_true_inv h0'
            obtain ⟨h0', hSh⟩ := and_true_inv h0'
            obtain ⟨h0', hD⟩ := and_true_inv h0'
            obtain ⟨hIdx, hTy⟩ := and_true_inv h0'
            have h1 := eqB_true hIdx
            have h2 := eqB_true hTy
            have h3 := eqB_true hD
            have h4 := eqB_true hSh
            have h5 := eqB_true hHf
            congr 1; cases sdS; cases sdF
            dsimp only at h1 h2 h3 h4 h5 hSlotEq
            rw [h1, h2, h3, h4, h5, hSlotEq]
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hSid, eqB_true hK, eqB_true hPr, eqB_true hFl,
          hTys _ _ (eqB_true hC), hRel.2.2.2 _ _ (eqB_true hC),
          hOptRw sB fB _ _ hB (fun f s h => by rw [hTys f s h, hRel.2.2.2 f s h]),
          hOptRw sDx fDx _ _ hDx (fun f s h => by rw [hTys f s h, hRel.2.2.2 f s h]),
          hOptRw sDy fDy _ _ hDy (fun f s h => by rw [hTys f s h, hRel.2.2.2 f s h]),
          evalIrSampleVal_eq_of_sampler_eq O mm sIr fIr env sTy.scalar fSid fK
            _ _ _ _ fPr fFl hSameSd]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | discard sC =>
    cases fPay with
    | discard fC =>
      unfold evalIrInstNonPhi; dsimp only
      cases sC with
      | none =>
        cases fC with
        | none => exact ⟨hRel.1, hRel.2.1, rfl, hRel.2.2.2⟩
        | some _ => cases hPm
      | some sId =>
        cases fC with
        | none => cases hPm
        | some fId =>
          simp only [optValMatches] at hPm
          dsimp only
          rw [hRel.2.2.2 _ _ (eqB_true hPm)]
          cases scalarBool (stF.vals fId) 0 with
          | true => simp only [↓reduceIte]; exact ⟨hRel.1, hRel.2.1, rfl, hRel.2.2.2⟩
          | false => simp only [Bool.false_eq_true, ↓reduceIte]; exact hRel
    | _ => cases hPm
  | storeOutput sO sV =>
    cases fPay with
    | storeOutput fO fV =>
      obtain ⟨hO, hV⟩ := and_true_inv hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hO, hCfgFields.2.2.1, hRel.2.1,
          hTys _ _ (eqB_true hV), hRel.2.2.2 _ _ (eqB_true hV)]
      exact ⟨hRel.1, rfl, hRel.2.2.1, hRel.2.2.2⟩
    | _ => cases hPm
  | loadRuntimeUniform sS sF sI =>
    cases fPay with
    | loadRuntimeUniform fS fF fI =>
      simp only [Bool.and_eq_true] at hPm
      obtain ⟨⟨hS, hF⟩, hI⟩ := hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hS, eqB_true hF, eqB_true hI]
      exact statesRel_match_some_matched hRel hNodup hMapped
    | _ => cases hPm
  | loadFunctionConstant sId =>
    cases fPay with
    | loadFunctionConstant fId =>
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true hPm]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | loadVertexStream s0 s1 s2 s3 s4 =>
    cases fPay with
    | loadVertexStream f0 f1 f2 f3 f4 =>
      simp only [Bool.and_eq_true] at hPm
      obtain ⟨⟨⟨⟨h0', h1⟩, h2⟩, _h3⟩, _h4⟩ := hPm
      unfold evalIrInstNonPhi; dsimp only
      rw [eqB_true h0', eqB_true h1, eqB_true h2, hCfg]
      exact statesRel_setVal_matched hRel hNodup hMapped
    | _ => cases hPm
  | phi sInc =>
    cases fPay with
    | phi fInc =>
      unfold evalIrInstNonPhi; dsimp only; exact hRel
    | _ => cases hPm

private theorem evalIrInst_matched_preserves_rel (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (f2s : Array (Option Nat)) (env : RuntimeEnv) (prevBb : Nat)
    (stS stF : IrExecState) (sIdx fIdx : Nat) (sInst fInst : IrInst)
    (hRel : StatesRel f2s stS stF)
    (hNodup : listNodupB (f2s.toList.filterMap id) = true)
    (hCfg : fIr.toCfg = { sIr.toCfg with samplers := fIr.samplers })
    (hSamp : irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true)
    (hContract : TileSample1To1Contract O env fusedPairs)
    (hTys : ∀ fId sId, remapVal f2s fId = some sId →
      (sIr.insts[sId]?.map (·.ty)) = (fIr.insts[fId]?.map (·.ty)))
    (hSi : sIr.insts[sIdx]? = some sInst) (hFi : fIr.insts[fIdx]? = some fInst)
    (hSr : sInst.result = sIdx) (hFr : fInst.result = fIdx)
    (hMapped : remapVal f2s fIdx = some sIdx)
    (hEq : instFusedEquiv fusedPairs sIr.samplers fIr.samplers f2s sInst fInst = true) :
    StatesRel f2s (evalIrInst O mm sIr env prevBb stS sIdx)
                  (evalIrInst O mm fIr env prevBb stF fIdx) := by
  unfold instFusedEquiv at hEq
  obtain ⟨h0, hBody⟩ := and_true_inv hEq
  obtain ⟨hTyB, hDeadB⟩ := and_true_inv h0
  have hTyEq := eqB_true hTyB
  have hDeadEq := eqB_true hDeadB
  unfold evalIrInst
  rw [hSi, hFi]
  by_cases hD : fInst.dead = true
  · simp [hD, hDeadEq ▸ hD]; exact hRel
  · have hLf : fInst.dead = false := Bool.eq_false_iff.mpr hD
    have hLs : sInst.dead = false := by rw [hDeadEq]; exact hLf
    simp only [hLf, hLs, Bool.false_eq_true, ↓reduceIte] at hBody ⊢
    rcases Bool.or_eq_true _ _ |>.mp hBody with hNormal | hCan
    · obtain ⟨hPm, hSampEq⟩ := and_true_inv hNormal
      cases hsP : sInst.payload with
      | phi sInc =>
        cases hfP : fInst.payload with
        | phi fInc =>
          dsimp only
          simp only [payloadFusedMatch, hsP, hfP] at hPm
          have hFind : ∀ (xs ys : List (Nat × Nat)),
              phiIncomingMatches f2s xs ys = true →
              match xs.find? (fun e => e.1 == prevBb), ys.find? (fun e => e.1 == prevBb) with
              | none, none => True
              | some (_, sv), some (_, fv) => remapVal f2s fv = some sv
              | _, _ => False := by
            intro xs
            induction xs with
            | nil =>
              intro ys hP; cases ys with
              | nil => trivial
              | cons _ _ => cases hP
            | cons x xRest ih =>
              intro ys hP; cases ys with
              | nil => cases hP
              | cons y yRest =>
                rcases x with ⟨sb, sv⟩; rcases y with ⟨fb, fv⟩
                unfold phiIncomingMatches at hP
                obtain ⟨h0', hTail⟩ := and_true_inv hP
                obtain ⟨hBb, hV⟩ := and_true_inv h0'
                have hBbEq := eqB_true hBb; subst hBbEq
                simp only [List.find?_cons]
                by_cases hm : (sb == prevBb) = true
                · simp [hm, eqB_true hV]
                · simp [hm]; exact ih yRest hTail
          have hRes := hFind sInc fInc hPm
          cases hX : sInc.find? (fun e => e.1 == prevBb) with
          | none =>
            cases hY : fInc.find? (fun e => e.1 == prevBb) with
            | none => dsimp only; exact hRel
            | some _ => rw [hX, hY] at hRes; cases hRes
          | some pX =>
            cases hY : fInc.find? (fun e => e.1 == prevBb) with
            | none => rw [hX, hY] at hRes; cases hRes
            | some pY =>
              rw [hX, hY] at hRes
              dsimp only
              rcases pX with ⟨_, sv⟩; rcases pY with ⟨_, fv⟩
              rw [hSr, hFr, hRel.2.2.2 fv sv hRes]
              exact statesRel_setVal_matched hRel hNodup hMapped
        | _ => simp [payloadFusedMatch, hsP, hfP] at hPm
      | _ =>
        cases hfP : fInst.payload with
        | phi _ => simp [payloadFusedMatch, hsP, hfP] at hPm
        | _ =>
          exact evalIrInstNonPhi_matched_rel O mm sIr fIr fusedPairs f2s env stS stF
            sIdx fIdx sInst fInst hRel hNodup hCfg hSamp hTys hSr hFr hMapped
            hTyEq hPm hSampEq
    · have hNotPhi : ∀ xs, sInst.payload ≠ .phi xs ∧ fInst.payload ≠ .phi xs := by
        intro xs; constructor
        · intro hc; unfold isCanonicalFusedSample at hCan; rw [hc] at hCan; cases hCan
        · intro hc; unfold isCanonicalFusedSample at hCan; rw [hc] at hCan
          generalize sInst.payload = sp at hCan; cases sp <;> cases hCan
      have hNonPhi := evalIrInstNonPhi_canonical_fused_rel O mm sIr fIr fusedPairs f2s env stS stF
        sIdx fIdx sInst fInst hRel hNodup hSamp hContract hSr hFr hMapped
        hTyEq hCan
      cases hsP : sInst.payload with
      | phi xs => exact absurd hsP (hNotPhi xs).1
      | _ =>
        cases hfP : fInst.payload with
        | phi xs => exact absurd hfP (hNotPhi xs).2
        | _ => simpa only [hsP, hfP] using hNonPhi

private theorem evalIrBlock_verifyBlockInsts_rel (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (f2s : Array (Option Nat)) (env : RuntimeEnv) (prevBb : Nat)
    (hNodup : listNodupB (f2s.toList.filterMap id) = true)
    (hCfg : fIr.toCfg = { sIr.toCfg with samplers := fIr.samplers })
    (hSamp : irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true)
    (hContract : TileSample1To1Contract O env fusedPairs)
    (hTys : ∀ fId sId, remapVal f2s fId = some sId →
      (sIr.insts[sId]?.map (·.ty)) = (fIr.insts[fId]?.map (·.ty))) :
    ∀ (sList fList : List Nat) (stS stF : IrExecState),
      verifyBlockInsts sIr fIr fusedPairs f2s sList fList = true →
      StatesRel f2s stS stF →
      StatesRel f2s (evalIrBlock O mm sIr env prevBb stS sList)
                    (evalIrBlock O mm fIr env prevBb stF fList) := by
  intro sList
  induction sList with
  | nil =>
    intro fList stS stF hV hRel
    cases fList with
    | nil => exact hRel
    | cons _ _ => cases hV
  | cons sIdx sRest ih =>
    intro fList stS stF hV hRel
    cases fList with
    | nil =>
      unfold verifyBlockInsts at hV
      cases hSi : sIr.insts[sIdx]? with
      | none => rw [hSi] at hV; cases hV
      | some sInst =>
        rw [hSi] at hV
        obtain ⟨hSkipB, hRest⟩ := and_true_inv hV
        have hSkip : sInst.dead = true ∨
            (isPureValuePayload sInst.payload = true ∧
             f2s.toList.contains (some sInst.result) = false) := by
          rcases Bool.or_eq_true _ _ |>.mp hSkipB with hD | hP
          · exact Or.inl hD
          · obtain ⟨hp, hu⟩ := and_true_inv hP
            exact Or.inr ⟨hp, by simpa using hu⟩
        have hRel' := evalIrInst_pure_skip_preserves_rel O mm sIr env prevBb f2s stS stF sIdx sInst
          hRel hSi hSkip
        exact ih [] _ stF hRest hRel'
    | cons fIdx fRest =>
      unfold verifyBlockInsts at hV
      cases hSi : sIr.insts[sIdx]? with
      | none => rw [hSi] at hV; cases hV
      | some sInst =>
        cases hFi : fIr.insts[fIdx]? with
        | none => rw [hSi, hFi] at hV; cases hV
        | some fInst =>
          rw [hSi, hFi] at hV
          by_cases hM : remapVal f2s fIdx = some sIdx
          · simp only [eqB, decide_eq_true hM, ↓reduceIte] at hV
            obtain ⟨h0, hRest⟩ := and_true_inv hV
            obtain ⟨h0, hEquiv⟩ := and_true_inv h0
            obtain ⟨hSr, hFr⟩ := and_true_inv h0
            have hRel' := evalIrInst_matched_preserves_rel O mm sIr fIr fusedPairs f2s env prevBb
              stS stF sIdx fIdx sInst fInst hRel hNodup hCfg hSamp hContract hTys
              hSi hFi (eqB_true hSr) (eqB_true hFr) hM hEquiv
            exact ih fRest _ _ hRest hRel'
          · simp only [eqB, decide_eq_false hM, Bool.false_eq_true, ↓reduceIte] at hV
            obtain ⟨hSkipB, hRest⟩ := and_true_inv hV
            have hSkip : sInst.dead = true ∨
                (isPureValuePayload sInst.payload = true ∧
                 f2s.toList.contains (some sInst.result) = false) := by
              rcases Bool.or_eq_true _ _ |>.mp hSkipB with hD | hP
              · exact Or.inl hD
              · obtain ⟨hp, hu⟩ := and_true_inv hP
                exact Or.inr ⟨hp, by simpa using hu⟩
            have hRel' := evalIrInst_pure_skip_preserves_rel O mm sIr env prevBb f2s stS stF sIdx sInst
              hRel hSi hSkip
            exact ih (fIdx :: fRest) _ stF hRest hRel'

private theorem evalIrFrom_verifyFusedMap_eq (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (f2s : Array (Option Nat)) (env : RuntimeEnv)
    (hCfg : fIr.toCfg = { sIr.toCfg with samplers := fIr.samplers })
    (hEvp : sIr.extraVsPosField = fIr.extraVsPosField)
    (hEfc : sIr.extraFsColorField = fIr.extraFsColorField)
    (hOfc : sIr.outFieldCount = fIr.outFieldCount)
    (hSamp : irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true)
    (hVM : verifyFusedMap sIr fIr fusedPairs f2s = true)
    (hContract : TileSample1To1Contract O env fusedPairs) :
    ∀ (fuel curBb prevBb : Nat) (stS stF : IrExecState),
      StatesRel f2s stS stF →
      evalIrFrom O mm sIr env fuel curBb prevBb stS =
      evalIrFrom O mm fIr env fuel curBb prevBb stF := by
  unfold verifyFusedMap at hVM
  obtain ⟨h0, hBlocksAll⟩ := and_true_inv hVM
  obtain ⟨h0, hTyAll⟩ := and_true_inv h0
  obtain ⟨h0, hNodup⟩ := and_true_inv h0
  obtain ⟨hF2sSz, hBlSz⟩ := and_true_inv h0
  have hTys : ∀ fId sId, remapVal f2s fId = some sId →
      (sIr.insts[sId]?.map (·.ty)) = (fIr.insts[fId]?.map (·.ty)) := by
    intro fId sId hM
    unfold remapVal at hM
    cases hf : f2s[fId]? with
    | none => rw [hf] at hM; cases hM
    | some o =>
      cases o with
      | none => rw [hf] at hM; cases hM
      | some s' =>
        rw [hf] at hM; injection hM with hs'; subst hs'
        have hLt : fId < fIr.insts.size := by
          rw [← eqB_true hF2sSz]
          by_cases hg : fId < f2s.size
          · exact hg
          · rw [Array.getElem?_eq_none (Nat.le_of_not_lt hg)] at hf; cases hf
        have hI := List.all_eq_true.mp hTyAll fId (List.mem_range.mpr hLt)
        rw [hf] at hI
        dsimp only at hI
        cases hsI : sIr.insts[s']? with
        | none => rw [hsI] at hI; cases hI
        | some sI =>
          cases hfI : fIr.insts[fId]? with
          | none => rw [hsI, hfI] at hI; cases hI
          | some fI =>
            rw [hsI, hfI] at hI
            dsimp only at hI
            simp only [Option.map_some, eqB_true (and_true_inv (and_true_inv hI).1).1]
  have hSzEq := eqB_true hBlSz
  intro fuel
  induction fuel with
  | zero => intro _ _ _ _ _; rfl
  | succ k ih =>
    intro curBb prevBb stS stF hRel
    unfold evalIrFrom
    by_cases hLt : curBb < fIr.blocks.size
    · have hLtS : curBb < sIr.blocks.size := hSzEq.symm ▸ hLt
      have hBbV := List.all_eq_true.mp hBlocksAll curBb (List.mem_range.mpr hLt)
      rw [Array.getElem?_eq_getElem hLtS, Array.getElem?_eq_getElem hLt] at hBbV ⊢
      dsimp only at hBbV ⊢
      obtain ⟨hInstsV, hTermV⟩ := and_true_inv hBbV
      have hRel' := evalIrBlock_verifyBlockInsts_rel O mm sIr fIr fusedPairs f2s env prevBb
        hNodup hCfg hSamp hContract hTys
        sIr.blocks[curBb].insts fIr.blocks[curBb].insts stS stF hInstsV hRel
      cases hsT : sIr.blocks[curBb].term <;> cases hfT : fIr.blocks[curBb].term
      all_goals simp only [verifyTerm, hsT, hfT] at hTermV ⊢
      all_goals try cases hTermV
      all_goals try dsimp only
      · rw [hRel'.2.1, hRel'.2.2.1]
        unfold finalizeIrOutputs; rw [hEvp, hEfc, hOfc]
      · rw [eqB_true hTermV]
        exact ih _ curBb _ _ hRel'
      · obtain ⟨h0', hE⟩ := and_true_inv hTermV
        obtain ⟨hC, hT⟩ := and_true_inv h0'
        rw [eqB_true hT, eqB_true hE, hRel'.2.2.2 _ _ (eqB_true hC)]
        exact ih _ curBb _ _ hRel'
    · have hGeS : ¬(curBb < sIr.blocks.size) := hSzEq.symm ▸ hLt
      rw [Array.getElem?_eq_none (Nat.le_of_not_lt hGeS),
          Array.getElem?_eq_none (Nat.le_of_not_lt hLt)]

private theorem evalIrInstNonPhi_samplers_irrel (O : ExtOracle) (mm : MathMode)
    (cfg : IrModuleCfg) (samplers' : Array IrSamplerInfo)
    (tyOf : Nat → Option ValueType) (env : RuntimeEnv) (st : IrExecState)
    (inst : IrInst)
    (hNotSample : ∀ sid kind coord b dx dy proj flip ap bd,
      inst.payload ≠ .sampleTex sid kind coord b dx dy proj flip ap bd) :
    evalIrInstNonPhi O mm cfg tyOf env st inst =
    evalIrInstNonPhi O mm { cfg with samplers := samplers' } tyOf env st inst := by
  unfold evalIrInstNonPhi
  cases hPay : inst.payload with
  | sampleTex sid kind coord b dx dy proj flip ap bd =>
    exact absurd hPay (hNotSample _ _ _ _ _ _ _ _ _ _)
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
    (hCfg : fIr.toCfg = { sIr.toCfg with samplers := fIr.samplers })
    (hSamp : irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true)
    (hInsts : irFusedInstsCompatible sIr fIr = true)
    (hContract : TileSample1To1Contract O env fusedPairs) :
    evalIrInstNonPhi O mm sIr.toCfg tyOf env st inst =
    evalIrInstNonPhi O mm fIr.toCfg tyOf env st inst := by
  cases hPay : inst.payload with
  | sampleTex sid kind coord biasOpt ddxOpt ddyOpt proj flip2D ap bd =>
    unfold irFusedInstsCompatible at hInsts
    have hInstOk := List.all_eq_true.mp (and_true_inv hInsts).2 inst hMem
    rw [hLive] at hInstOk
    simp only [hPay, Bool.false_eq_true, ↓reduceIte] at hInstOk
    have hPreClean : (ap || bd.isSome) = false := by
      cases hpc : (ap || bd.isSome) with
      | false => rfl
      | true => rw [hpc] at hInstOk; simp at hInstOk
    simp only [hPreClean, Bool.false_eq_true, ↓reduceIte] at hInstOk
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
      (by intro _ _ _ _ _ _ _ _ _ _ hc; rw [hPay] at hc; cases hc)

theorem evalIrInst_fused_tile_equiv (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (instIdx : Nat)
    (hCfg : fIr.toCfg = { sIr.toCfg with samplers := fIr.samplers })
    (hSamp : irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true)
    (hInsts : irFusedInstsCompatible sIr fIr = true)
    (hContract : TileSample1To1Contract O env fusedPairs) :
    evalIrInst O mm sIr env prevBb st instIdx =
    evalIrInst O mm fIr env prevBb st instIdx := by
  have hInstEq : sIr.insts = fIr.insts := eqB_true (and_true_inv hInsts).1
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
        (fun j => fIr.insts[j]?.map (·.ty)) st inst hMem hLive hCfg hSamp hInsts hContract
      rw [hNonPhi]

theorem evalIrBlock_fused_tile_equiv (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (insts : List Nat)
    (hCfg : fIr.toCfg = { sIr.toCfg with samplers := fIr.samplers })
    (hSamp : irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true)
    (hInsts : irFusedInstsCompatible sIr fIr = true)
    (hContract : TileSample1To1Contract O env fusedPairs) :
    evalIrBlock O mm sIr env prevBb st insts =
    evalIrBlock O mm fIr env prevBb st insts := by
  have hStep : ∀ (s0 : IrExecState) (x : Nat),
      evalIrInst O mm sIr env prevBb s0 x = evalIrInst O mm fIr env prevBb s0 x :=
    fun s0 x => evalIrInst_fused_tile_equiv O mm sIr fIr fusedPairs env prevBb s0 x
      hCfg hSamp hInsts hContract
  unfold evalIrBlock
  have hFn : evalIrInst O mm sIr env prevBb = evalIrInst O mm fIr env prevBb := by
    funext s0 x; exact hStep s0 x
  rw [hFn]

theorem evalIrFrom_fused_tile_equiv (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (fuel curBb prevBb : Nat) (st : IrExecState)
    (hCfg : fIr.toCfg = { sIr.toCfg with samplers := fIr.samplers })
    (hBl : sIr.blocks = fIr.blocks)
    (hEvp : sIr.extraVsPosField = fIr.extraVsPosField)
    (hEfc : sIr.extraFsColorField = fIr.extraFsColorField)
    (hOfc : sIr.outFieldCount = fIr.outFieldCount)
    (hSamp : irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true)
    (hInsts : irFusedInstsCompatible sIr fIr = true)
    (hContract : TileSample1To1Contract O env fusedPairs) :
    evalIrFrom O mm sIr env fuel curBb prevBb st =
    evalIrFrom O mm fIr env fuel curBb prevBb st := by
  induction fuel generalizing curBb prevBb st with
  | zero => rfl
  | succ k ih =>
    unfold evalIrFrom
    rw [hBl]
    cases hb : fIr.blocks[curBb]? with
    | none => rfl
    | some bb =>
      dsimp only
      rw [evalIrBlock_fused_tile_equiv O mm sIr fIr fusedPairs env prevBb st bb.insts
            hCfg hSamp hInsts hContract]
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
    evalIr O mm sIr env fuel = evalIr O mm fIr env fuel := by
  obtain ⟨hCfg, hEvp, hEfc, hOfc, hSamp, f2s, hVM⟩ := toCfg_eq_fields hValid
  exact evalIrFrom_verifyFusedMap_eq O mm sIr fIr fusedPairs f2s env
    hCfg hEvp hEfc hOfc hSamp hVM hContract fuel 0 0 initIrState initIrState
    ⟨rfl, rfl, rfl, fun _ _ _ => rfl⟩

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
    | .sampleTex s _ _ _ _ _ _ _ _ _ =>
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
    (allowPs1Proj : Bool := false) (bumpDelta : Option Nat := none)
    (hCov : (irLiveExternalSamplerMask m &&& claimedMask) = irLiveExternalSamplerMask m)
    (hMem : inst ∈ m.insts.toList) (hLive : inst.dead = false)
    (hPay : inst.payload = .sampleTex sid kind coord b dx dy proj flip2D allowPs1Proj bumpDelta)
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
      | sampleTex s _ _ _ _ _ _ _ _ _ =>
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
    (∀ ot, b.optTrace = some ot → validateIrOpt ot.mode ot.preIr ot.postIr ot.witness = true) ∧
    (∀ abt, b.abiTrace = some abt →
      validateRuntimeAbi abt.mode abt.cfg abt.preIr abt.midIr abt.postIr abt.abi
        abt.abiWitness abt.optWitness = true) ∧
    (∀ at', b.airTrace = some at' →
      validateIrToAir at'.mode at'.preIr at'.expIr at'.air at'.witness = true ∧
      ∃ hex bs, at'.mtlbHex = some hex ∧ decodeHexBytes hex = .ok bs ∧
        verifyMetallibMatchesTrace bs at'.mode at'.expIr at'.air = .ok ()) ∧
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
    · rename_i h1b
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
                refine ⟨?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
                · intro dt hd; rw [hd] at h1; dsimp only at h1; unfold validateD3dbcToIr; rw [h1]
                · intro ot ho; rw [ho] at h1b; dsimp only at h1b; unfold validateIrOpt; rw [h1b]
                · intro abt ha; rw [ha] at h2; dsimp only at h2; unfold validateRuntimeAbi; rw [h2]
                · intro at' ha
                  rw [ha] at h3
                  dsimp only at h3
                  cases hAir : validateIrToAirWithReason at'.mode at'.preIr at'.expIr
                      at'.air at'.witness with
                  | error e => simp [hAir] at h3
                  | ok u =>
                    cases u
                    simp only [hAir] at h3
                    refine ⟨by unfold validateIrToAir; rw [hAir], ?_⟩
                    cases hHex : at'.mtlbHex with
                    | none => simp [hHex] at h3
                    | some hex =>
                      simp only [hHex] at h3
                      cases hDec : decodeHexBytes hex with
                      | error e => simp [hDec, bind, Except.bind] at h3
                      | ok bs =>
                        simp only [hDec, bind, Except.bind] at h3
                        cases hV : verifyMetallibMatchesTrace bs at'.mode at'.expIr at'.air with
                        | error e => simp [hV] at h3
                        | ok u2 => cases u2; exact ⟨hex, bs, rfl, hDec, hV⟩
                · intro mt hm; rw [hm] at h4; dsimp only at h4; unfold validateIrToMsl; rw [h4]
                · intro lt hl; rw [hl] at h5; exact h5
                · intro pct hp; rw [hp] at h6; exact h6
                · intro ft hf; rw [hf] at h; exact h

theorem validateCrossBundle_checks_hold (b : CrossBundle)
    (h : validateCrossBundle b = true) :
    (∀ dt, b.d3dbcTrace = some dt → validateD3dbcToIr dt = true) ∧
    (∀ ot, b.optTrace = some ot → validateIrOpt ot.mode ot.preIr ot.postIr ot.witness = true) ∧
    (∀ abt, b.abiTrace = some abt →
      validateRuntimeAbi abt.mode abt.cfg abt.preIr abt.midIr abt.postIr abt.abi
        abt.abiWitness abt.optWitness = true) ∧
    (∀ at', b.airTrace = some at' →
      validateIrToAir at'.mode at'.preIr at'.expIr at'.air at'.witness = true ∧
      ∃ hex bs, at'.mtlbHex = some hex ∧ decodeHexBytes hex = .ok bs ∧
        verifyMetallibMatchesTrace bs at'.mode at'.expIr at'.air = .ok ()) ∧
    (∀ mt, b.mslTrace = some mt →
      validateIrToMsl mt.mode mt.ir mt.prog = true) ∧
    (∀ lt, b.loweringTrace = some lt →
      validateTbdrLoweringWithReason lt = .ok ()) ∧
    (∀ pct, b.psCoordTrace = some pct →
      validatePsCoordWithReason pct = .ok ()) ∧
    (∀ ft, b.fusionTrace = some ft →
      validateFusionWithReason ft = .ok ()) ∧
    checkTbdrTileBindings b.tbdrCtx b.usageClaim.fusedTilePairs = true ∧
    (∀ sIr at', b.serialIr = some sIr → b.airTrace = some at' →
      irFusedReplacementValid sIr at'.preIr b.usageClaim.fusedTilePairs = true) ∧
    (∀ sIr mt, b.serialIr = some sIr → b.mslTrace = some mt →
      irFusedReplacementValid sIr mt.ir b.usageClaim.fusedTilePairs = true) ∧
    (∀ dt ot, b.d3dbcTrace = some dt → b.optTrace = some ot → dt.ir = ot.preIr) ∧
    (∀ ot abt, b.optTrace = some ot → b.abiTrace = some abt → ot.postIr = abt.preIr) ∧
    (∀ abt at', b.abiTrace = some abt → b.airTrace = some at' → abt.postIr = at'.preIr) ∧
    (∀ abt mt, b.abiTrace = some abt → b.mslTrace = some mt → abt.postIr = mt.ir) ∧
    (∀ at' mt, b.airTrace = some at' → b.mslTrace = some mt → at'.preIr = mt.ir) ∧
    (∀ lt, b.loweringTrace = some lt → ∃ oid, b.drawOpId = some oid) := by
  have hOk := (validateCrossBundle_ok_iff b).mp h
  unfold validateCrossBundleWithReason at hOk
  cases hReq : checkRequiredSections b with
  | error e => simp [hReq] at hOk
  | ok _ =>
    simp only [hReq] at hOk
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
        have ⟨hDtOtNeg, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨hOtAbtNeg, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨hAbtAirNeg, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨hAbtMslNeg, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨hAirMslNeg, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨hSerPrimaryNeg, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨hSerMslNeg, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨hTbdrNeg, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
        have ⟨hLowOidNeg, _⟩ := not_eq_true_of_if_error hOk
        have hTbdr : checkTbdrTileBindings b.tbdrCtx b.usageClaim.fusedTilePairs = true := by
          cases ht : checkTbdrTileBindings b.tbdrCtx b.usageClaim.fusedTilePairs with
          | true => rfl
          | false => rw [ht] at hTbdrNeg; cases hTbdrNeg
        have hSerAir : ∀ sIr at', b.serialIr = some sIr → b.airTrace = some at' →
            irFusedReplacementValid sIr at'.preIr b.usageClaim.fusedTilePairs = true := by
          intro sIr at' hS hA
          have hEqP : irP = at'.preIr := by
            unfold primaryIrOf at hp
            rw [hA] at hp
            exact (Option.some.inj hp).symm
          rw [hS, hEqP] at hSerPrimaryNeg
          dsimp only at hSerPrimaryNeg
          cases hf : irFusedReplacementValid sIr at'.preIr b.usageClaim.fusedTilePairs with
          | true => rfl
          | false => rw [hf] at hSerPrimaryNeg; cases hSerPrimaryNeg
        have hSerMsl : ∀ sIr mt, b.serialIr = some sIr → b.mslTrace = some mt →
            irFusedReplacementValid sIr mt.ir b.usageClaim.fusedTilePairs = true := by
          intro sIr mt hS hM
          rw [hS, hM] at hSerMslNeg
          dsimp only at hSerMslNeg
          cases hf : irFusedReplacementValid sIr mt.ir b.usageClaim.fusedTilePairs with
          | true => rfl
          | false => rw [hf] at hSerMslNeg; cases hSerMslNeg
        have hDtOt : ∀ dt ot, b.d3dbcTrace = some dt → b.optTrace = some ot → dt.ir = ot.preIr := by
          intro dt ot hD hO
          rw [hD, hO] at hDtOtNeg
          dsimp only at hDtOtNeg
          cases he : eqB dt.ir ot.preIr with
          | true => exact eqB_true he
          | false => rw [he] at hDtOtNeg; cases hDtOtNeg
        have hOtAbt : ∀ ot abt, b.optTrace = some ot → b.abiTrace = some abt → ot.postIr = abt.preIr := by
          intro ot abt hO hA
          rw [hO, hA] at hOtAbtNeg
          dsimp only at hOtAbtNeg
          cases he : eqB ot.postIr abt.preIr with
          | true => exact eqB_true he
          | false => rw [he] at hOtAbtNeg; cases hOtAbtNeg
        have hAbtAir : ∀ abt at', b.abiTrace = some abt → b.airTrace = some at' → abt.postIr = at'.preIr := by
          intro abt at' hA hR
          rw [hA, hR] at hAbtAirNeg
          dsimp only at hAbtAirNeg
          cases he : eqB abt.postIr at'.preIr with
          | true => exact eqB_true he
          | false => rw [he] at hAbtAirNeg; cases hAbtAirNeg
        have hAbtMsl : ∀ abt mt, b.abiTrace = some abt → b.mslTrace = some mt → abt.postIr = mt.ir := by
          intro abt mt hA hM
          rw [hA, hM] at hAbtMslNeg
          dsimp only at hAbtMslNeg
          cases he : eqB abt.postIr mt.ir with
          | true => exact eqB_true he
          | false => rw [he] at hAbtMslNeg; cases hAbtMslNeg
        have hAirMsl : ∀ at' mt, b.airTrace = some at' → b.mslTrace = some mt → at'.preIr = mt.ir := by
          intro at' mt hR hM
          rw [hR, hM] at hAirMslNeg
          dsimp only at hAirMslNeg
          cases he : eqB at'.preIr mt.ir with
          | true => exact eqB_true he
          | false => rw [he] at hAirMslNeg; cases hAirMslNeg
        have hLowOid : ∀ lt, b.loweringTrace = some lt → ∃ oid, b.drawOpId = some oid := by
          intro lt hL
          rw [hL] at hLowOidNeg
          cases ho : b.drawOpId with
          | none => rw [ho] at hLowOidNeg; cases hLowOidNeg
          | some oid => exact ⟨oid, rfl⟩
        exact ⟨hSubs.1, hSubs.2.1, hSubs.2.2.1, hSubs.2.2.2.1, hSubs.2.2.2.2.1,
               hSubs.2.2.2.2.2.1, hSubs.2.2.2.2.2.2.1, hSubs.2.2.2.2.2.2.2,
               hTbdr, hSerAir, hSerMsl, hDtOt, hOtAbt, hAbtAir, hAbtMsl, hAirMsl, hLowOid⟩

theorem shader_air_tbdr_fused_sound {α : Type}
    (O : ExtOracle) (hL : LawfulOracle O) (alg : GpuAlgebra α)
    (b : CrossBundle) (sIr : IrModule) (at' : ParsedTrace) (lt : LoweringTrace)
    (env : RuntimeEnv) (m0 : Mem α) (fuelIr : Nat) (obsIr : FinalObs)
    (hVal : validateCrossBundle b = true)
    (hSer : b.serialIr = some sIr)
    (hAir : b.airTrace = some at')
    (hLow : b.loweringTrace = some lt)
    (hContract : TileSample1To1Contract O env b.usageClaim.fusedTilePairs)
    (hEnv : envWellTyped O at'.expIr.toCfg env)
    (hInLen : ∀ iid info, at'.expIr.toCfg.inputs[iid]? = some info →
      (env.inputVal iid).length = info.ty.lanes)
    (hAirInLen : ∀ iid kt lanes dt,
      AirParamRole.input iid kt lanes dt ∈ at'.air.params.toList →
      (env.inputVal iid).length = lanes)
    (hInit : ∀ t a s, m0 t a s = evalSymVal alg (symInitMem lt.initUndef t a s))
    (hSerRun : evalIr O at'.mode sIr env fuelIr = .done obsIr) :
    (∃ oid, b.drawOpId = some oid) ∧
    (∃ fuelAir, evalAir O at'.mode at'.air env fuelAir = .done obsIr) ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).fault = none ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).obs =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).obs ∧
    (∀ t a s, (t, a, s) ∈ lt.liveOut →
      (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).dramMem t a s =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).mem t a s) := by
  have hS := validateCrossBundle_checks_hold b hVal
  have hAirV := (hS.2.2.2.1 at' hAir).1
  have hLowV := hS.2.2.2.2.2.1 lt hLow
  have hFusedValid := hS.2.2.2.2.2.2.2.2.2.1 sIr at' hSer hAir
  have hOid := hS.2.2.2.2.2.2.2.2.2.2.2.2.2.2.2.2 lt hLow
  have hFusedRun : evalIr O at'.mode at'.preIr env fuelIr = .done obsIr := by
    rw [← evalIr_fused_tile_equiv O at'.mode sIr at'.preIr b.usageClaim.fusedTilePairs env fuelIr
          hFusedValid hContract]
    exact hSerRun
  exact ⟨hOid,
         validateIrToAir_sound O hL at'.mode env at'.preIr at'.expIr at'.air at'.witness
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
    (hContract : TileSample1To1Contract O env b.usageClaim.fusedTilePairs)
    (hInit : ∀ t a s, m0 t a s = evalSymVal alg (symInitMem lt.initUndef t a s))
    (hSerRun : evalIr O mt.mode sIr env fuelIr = .done obsIr)
    (hMslRun : evalMslProgram O mt.mode mt.ir mt.prog env fuelMsl = .done obsMsl) :
    abt.postIr = mt.ir ∧
    (∃ oid, b.drawOpId = some oid) ∧
    evalIr O mt.mode mt.ir env fuelIr = .done obsIr ∧
    validateMslBindings mt.ir mt.prog.abi = true ∧
    (∃ st fl,
      evalMslStmts O mt.mode mt.ir.toCfg env false fuelMsl (initMslState mt.ir mt.prog) mt.prog.body = .ok st fl ∧
      obsMsl = { outputs := finalizeIrOutputs mt.ir st.outputs, discarded := st.discarded }) ∧
    (∀ fuel', fuelMsl ≤ fuel' → evalMslProgram O mt.mode mt.ir mt.prog env fuel' = .done obsMsl) ∧
    (abt.abi.halfSampleSafeMask &&& fusedTileMaskOf abt.cfg.fusedTilePairs) = 0 ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).fault = none ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).obs =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).obs ∧
    (∀ t a s, (t, a, s) ∈ lt.liveOut →
      (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).dramMem t a s =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).mem t a s) := by
  have hS := validateCrossBundle_checks_hold b hVal
  have hAbiV := hS.2.2.1 abt hAbi
  have hMslV := hS.2.2.2.2.1 mt hMsl
  have hLowV := hS.2.2.2.2.2.1 lt hLow
  have hFusedValid := hS.2.2.2.2.2.2.2.2.2.2.1 sIr mt hSer hMsl
  have hAbtMsl := hS.2.2.2.2.2.2.2.2.2.2.2.2.2.2.1 abt mt hAbi hMsl
  have hOid := hS.2.2.2.2.2.2.2.2.2.2.2.2.2.2.2.2 lt hLow
  have hFusedRun : evalIr O mt.mode mt.ir env fuelIr = .done obsIr := by
    rw [← evalIr_fused_tile_equiv O mt.mode sIr mt.ir b.usageClaim.fusedTilePairs env fuelIr
          hFusedValid hContract]
    exact hSerRun
  have hAbiContract : validateAbiContract abt.cfg abt.postIr abt.abi = true :=
    (validateRuntimeAbi_checks_hold abt.mode abt.cfg abt.preIr abt.midIr abt.postIr
      abt.abi abt.abiWitness abt.optWitness hAbiV).1
  have hDisj := (abiContract_halfSample_disjoint_sound abt.cfg abt.postIr abt.abi hAbiContract).2.2.2
  have hMslSnd := validateIrToMsl_sound O hL mt.mode mt.ir mt.prog env fuelMsl obsMsl hMslV hMslRun
  exact ⟨hAbtMsl, hOid, hFusedRun, hMslSnd.1, hMslSnd.2.2.1, hMslSnd.2.2.2, hDisj,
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
    abt.postIr = at'.preIr ∧
    abt.postIr = mt.ir ∧
    (∃ oid, b.drawOpId = some oid) ∧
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
  have hS := validateCrossBundle_checks_hold b hVal
  have hD3dSnd := validateD3dbcToIr_checks_hold dt (hS.1 dt hD3d)
  have hAbtAir := hS.2.2.2.2.2.2.2.2.2.2.2.2.2.1 abt at' hAbi hAir
  have hAirSnd := shader_air_tbdr_fused_sound O hAirL alg b sIr at' lt env m0 fuelIr obsIr
    hVal hSer hAir hLow hContract hEnv hInLen hAirInLen hInit hSerAirRun
  have hMslSnd := shader_msl_tbdr_fused_sound O hMslL alg b sIr abt mt lt env m0
    fuelIr fuelMsl obsIr obsMsl hVal hSer hAbi hMsl hLow hContract hInit hSerMslRun hMslRun
  exact ⟨hAbtAir, hMslSnd.1, hAirSnd.1, hD3dSnd.1, hAirSnd.2.1, hMslSnd.2.2.2.1,
         hMslSnd.2.2.2.2.2.2.1, hAirSnd.2.2.1, hAirSnd.2.2.2.1, hAirSnd.2.2.2.2⟩

end Dxmt9CrossValidator