import Dxmt9AirValidator.ValidatorCore
import Dxmt9AirValidator.ValidatorLemmas

/-!
# Certified AIR Validator — End-to-End Soundness (`F-SHADER-3.1`–`3.4`)

Proves that any `(preIr, expIr, air, w)` accepted by `validateIrToAir` preserves
observable shader semantics (`outputs`, `discarded`) under every lawful oracle
`O` and well-typed runtime environment `env`, and that observations agree uniquely.
-/

namespace Dxmt9AirValidator

-- ============================================================================
-- Inductive Block-Entry Simulation Relation & Factored Soundness Proofs
-- ============================================================================

structure BlockSimInv (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (expIr : IrModule) (air : AirModule) (w : TranslationWitness)
    (avail : Array (List Nat)) (vlk : Nat → Nat → Nat)
    (prevIrBb irBb emitBb : Nat) (irSt : IrExecState) (airSt : AirExecState) : Prop where
  mapped : w.irToEmitBb[irBb]?.join = some emitBb
  entry_iff : irBb = 0 ↔ emitBb = 0
  env_ty : irEnvWellTyped expIr irSt.vals
  dom_empty : ∀ id, expIr.insts[id]? = none → irSt.vals id = []
  len_edge : ∀ id ∈ edgeLiveVals expIr avail prevIrBb irBb,
    ∃ inst, expIr.insts[id]? = some inst ∧ (irSt.vals id).length = inst.ty.lanes
  closed_edge : ∀ id ∈ edgeLiveVals expIr avail prevIrBb irBb,
    isClosedIrSeed expIr air w id = true →
    ∀ hist, irSt.vals id = evalSymV O mm env irSt.vals hist (seedSymForIr expIr air w id)
  val_match : ∀ id ∈ edgeLiveVals expIr avail prevIrBb irBb, ∀ airId, w.valMap[id]?.join = some airId →
    airSt.vals airId = .vec (packLanes (effectiveMask expIr w id) (irSt.vals id))
  base_vals : ∀ id, id < airParamEnd air → airSt.vals id = (initAirState air env).vals id
  aux_alloca : irBb ≠ 0 → ∀ sid aid, w.scratchAllocaIds[sid]?.join = some aid →
    airSt.vals aid = .ptr (.scratch sid 0 false)
  aux_stream : irBb ≠ 0 → ∀ s rid, w.rawStreamBaseIds[s]?.join = some rid →
    airSt.vals rid = .vec [.vI32 (evalRawStreamBase expIr.toCfg env s)]
  aux_fetch4 : irBb ≠ 0 → ∀ (s fid : Nat) (sd : IrSamplerInfo), w.fetch4OfsIds[s]?.join = some fid →
    expIr.samplers[s]? = some sd →
    airSt.vals fid = .vec [
      .vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texWidth sd.index sd.isDepth))),
      .vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texHeight sd.index sd.isDepth)))]
  sc_eq : ∀ sid idx, airSt.scratches sid idx = irSt.scratches sid idx
  sc_len : ∀ sid idx, (irSt.scratches sid idx).length = 4
  sc_f32 : ∀ sid idx lane, svalHasScalar .float32 ((irSt.scratches sid idx).getD lane .vUndef)
  sc_zero : irBb = 0 → ∀ sid idx,
    irSt.scratches sid idx = [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32]
  outs_empty : irSt.outputs = []
  disc_eq : airSt.discarded = irSt.discarded
  vlk_ok : vlkSound O irSt.vals vlk

private theorem evalIrBlock_phi_step_sound (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (expIr : IrModule) (air : AirModule) (w : TranslationWitness)
    (avail : Array (List Nat)) (vlk : Nat → Nat → Nat)
    (prevIrBb prevEmitBb irBb emitBb : Nat) (irSt : IrExecState) (airSt : AirExecState)
    (bb : IrBlock) (irPhis irBody : List Nat) (airInsts airPhis airBody : List AirInst)
    (hSim : BlockSimInv O mm env expIr air w avail vlk prevIrBb irBb emitBb irSt airSt)
    (hPred : irBb ≠ 0 → ∃ pbb, expIr.blocks[prevIrBb]? = some pbb ∧
      w.irToEmitBb[prevIrBb]?.join = some prevEmitBb ∧
      (irTermSuccs pbb.term).contains irBb = true)
    (hTypeWf : checkIrTypeWf expIr = true) (hLaneWf : checkIrLaneWf expIr = true)
    (hEntNoPhi : checkEntryNoPhi expIr = true)
    (hAvail0 : (avail.getD 0 []).isEmpty = true)
    (hBb : expIr.blocks[irBb]? = some bb) (hAirBb : air.blocks[emitBb]? = some airInsts)
    (hIrSplit : splitIrPhis expIr bb.insts = (irPhis, irBody))
    (hAirSplit : splitAirPhis airInsts = (airPhis, airBody))
    (hPhiOk : checkBlockPhis expIr w irBb irPhis airPhis = true)
    (hNoClob : checkAirNoClobber air w (avail.getD irBb []) airInsts = true)
    (hFreshAt : ∀ ai ∈ airInsts, ∀ rid, ai.result = some rid →
      rid ≥ airParamEnd air ∧ (emitBb ≠ 0 → rid ∉ auxIdList w))
    (hPhiDefsFresh : (defsOfList expIr irPhis).all (fun r => !(avail.getD irBb []).contains r) = true)
    (hPhiIncOk : ∀ idx ∈ irPhis, (match expIr.insts[idx]? with
      | some inst =>
        if inst.dead then true
        else match inst.payload with
          | .phi inc =>
            (List.range expIr.blocks.size).all fun p =>
              if !(w.irToEmitBb[p]?.join).isSome then true
              else match expIr.blocks[p]? with
                | some pbb =>
                  if !(irTermSuccs pbb.term).contains irBb then true
                  else match inc.find? (fun e => e.1 == p) with
                    | some (_, v) =>
                      (dedupAdd (avail.getD p []) (defsOfList expIr pbb.insts)).contains v &&
                      (phiIncomingFrom expIr irBb p).contains v
                    | none => false
                | none => true
          | _ => true
      | none => true) = true)
    (hVlkPhi : ∀ idx ∈ irPhis, (match expIr.insts[idx]? with
      | some inst =>
        if inst.dead then true
        else match inst.payload with
          | .phi inc =>
            (List.range inst.ty.lanes).all fun lane =>
              let req := vlk inst.result lane
              inc.all fun e => vlkCovers (vlk e.2 lane) req
          | _ => true
      | none => true) = true) :
    let irStPhi := evalIrBlock O mm expIr env prevIrBb irSt irPhis
    let aAfterPhi := dedupAdd (avail.getD irBb []) (defsOfList expIr irPhis)
    ∃ airStPhi,
      evalAirBlock O mm air.isVs env prevEmitBb airSt airPhis = .cont airStPhi ∧
      airStPhi.scratches = airSt.scratches ∧
      airStPhi.discarded = airSt.discarded ∧
      irStPhi.scratches = irSt.scratches ∧
      irStPhi.outputs = irSt.outputs ∧
      irStPhi.discarded = irSt.discarded ∧
      irEnvWellTyped expIr irStPhi.vals ∧
      (∀ id, expIr.insts[id]? = none → irStPhi.vals id = []) ∧
      (∀ id ∈ aAfterPhi, ∃ inst, expIr.insts[id]? = some inst ∧ (irStPhi.vals id).length = inst.ty.lanes) ∧
      (∀ id ∈ aAfterPhi, isClosedIrSeed expIr air w id = true →
        ∀ hist, irStPhi.vals id = evalSymV O mm env irStPhi.vals hist (seedSymForIr expIr air w id)) ∧
      (∀ id ∈ aAfterPhi, ∀ airId, w.valMap[id]?.join = some airId →
        airStPhi.vals airId = .vec (packLanes (effectiveMask expIr w id) (irStPhi.vals id))) ∧
      (∀ id, (∀ p ∈ airPhis, p.result ≠ some id) → airStPhi.vals id = airSt.vals id) ∧
      vlkSound O irStPhi.vals vlk := by
  have _ := hAirBb
  have hIrPhisArePhi := splitIrPhis_all_phi expIr bb.insts irPhis irBody hIrSplit
  have hAirPhisArePhi := splitAirPhis_all_phi airInsts airPhis airBody hAirSplit
  have hPhiDisjIr : checkPhisDisjointIr expIr irPhis = true := by
    unfold checkBlockPhis at hPhiOk
    exact (Bool.and_eq_true _ _ |>.mp (Bool.and_eq_true _ _ |>.mp hPhiOk).1).1
  have hPhiDisjAir : checkPhisDisjointAir airPhis = true := by
    unfold checkBlockPhis at hPhiOk
    exact (Bool.and_eq_true _ _ |>.mp (Bool.and_eq_true _ _ |>.mp hPhiOk).1).2
  have hPhiAllMatch := List.all_eq_true.mp (Bool.and_eq_true _ _ |>.mp hPhiOk).2
  have hIrPhiPres := evalIrBlock_phi_preserves_non_phi O mm expIr env prevIrBb irSt irPhis hIrPhisArePhi
  rcases evalAirBlock_phi_cont O mm air.isVs env prevEmitBb airPhis airSt hAirPhisArePhi with
    ⟨airStPhi, hAirPhiEq, hAirPhiSc, hAirPhiDisc, hAirPhiValPres⟩
  have hNoPhiIf0 : irBb = 0 → ∀ idx ∈ irPhis, match expIr.insts[idx]? with
      | some i => i.dead = true | none => True := by
    intro h0 idx hidx; subst h0
    unfold checkEntryNoPhi at hEntNoPhi
    simp only [hBb, List.all_eq_true] at hEntNoPhi
    have h1 := hEntNoPhi idx (splitIrPhis_phi_mem expIr bb.insts irPhis irBody hIrSplit idx hidx)
    have h2 := hIrPhisArePhi idx hidx
    cases hi : expIr.insts[idx]? with
    | none => trivial
    | some i =>
      simp only [hi] at h1 h2
      rcases h2 with hd | ⟨_, hp⟩
      · exact hd
      · simp [isLivePhiIr, hi, hp] at h1; exact h1
  have hInEdgeOfAvail : ∀ id ∈ avail.getD irBb [], id ∈ edgeLiveVals expIr avail prevIrBb irBb := by
    intro id hid
    unfold edgeLiveVals
    by_cases h0 : (irBb == 0) = true
    · have h0' : irBb = 0 := beq_iff_eq.mp h0
      subst h0'
      cases hl : avail.getD 0 [] with
      | nil => rw [hl] at hid; cases hid
      | cons _ _ => rw [hl] at hAvail0; cases hAvail0
    · have h0f := Bool.eq_false_iff.mpr h0
      simp only [h0f, Bool.false_eq_true, ↓reduceIte]
      exact mem_dedupAdd_left hid
  have hPhiEdgeMem : ∀ idx ∈ irPhis, ∀ inst inc, expIr.insts[idx]? = some inst → inst.dead = false →
      inst.payload = .phi inc → ∀ pbb, expIr.blocks[prevIrBb]? = some pbb →
      w.irToEmitBb[prevIrBb]?.join = some prevEmitBb → (irTermSuccs pbb.term).contains irBb = true →
      ∃ irV, (inc.find? (fun e => e.1 == prevIrBb)).map Prod.snd = some irV ∧
        irV ∈ edgeLiveVals expIr avail prevIrBb irBb := by
    intro idx hMem inst inc hi hd hp pbb hpbb hpMap hpSucc
    have hAtP := hPhiIncOk idx hMem
    simp only [hi, hd, Bool.false_eq_true, ↓reduceIte, hp, List.all_eq_true] at hAtP
    have h1 := hAtP prevIrBb (List.mem_range.mpr (getElem?_lt_size hpbb))
    simp only [hpMap, Option.isSome_some, Bool.not_true, Bool.false_eq_true, ↓reduceIte,
               hpbb, hpSucc] at h1
    cases hf : inc.find? (fun e => e.1 == prevIrBb) with
    | none => simp [hf] at h1
    | some pair =>
      simp only [hf, Bool.and_eq_true] at h1
      have hInPhiInc := List.contains_iff_mem.mp h1.2
      have hNot0 : (irBb == 0) = false := beq_false_of_ne (fun h0 => by
        have hd' := hNoPhiIf0 h0 idx hMem; simp only [hi, hd] at hd'; cases hd')
      refine ⟨pair.2, by simp, ?_⟩
      unfold edgeLiveVals; simp only [hNot0, Bool.false_eq_true, ↓reduceIte]
      exact mem_dedupAdd_right hInPhiInc
  have hNotOvwOfIn : ∀ id ∈ avail.getD irBb [],
      ∀ idx ∈ irPhis, match expIr.insts[idx]? with
        | some i => i.dead = true ∨ i.result ≠ id | none => True := by
    intro id hIn idx hm
    cases hi : expIr.insts[idx]? with
    | none => trivial
    | some i =>
      cases hd : i.dead with
      | true => exact Or.inl hd
      | false =>
        right; intro heq
        have hPhiP := hIrPhisArePhi idx hm; rw [hi] at hPhiP
        rcases hPhiP with hd' | ⟨_, hp⟩
        · rw [hd] at hd'; cases hd'
        · have hInP : i.result ∈ defsOfList expIr irPhis :=
            List.mem_filterMap.mpr ⟨idx, hm, by simp [hi, hd, hp]⟩
          have hNo := List.all_eq_true.mp hPhiDefsFresh i.result hInP
          rw [heq, List.contains_iff_mem.mpr hIn] at hNo; cases hNo
  refine ⟨airStPhi, hAirPhiEq, hAirPhiSc, hAirPhiDisc, hIrPhiPres.1, hIrPhiPres.2.1, hIrPhiPres.2.2.1,
          ?_, ?_, ?_, ?_, ?_, hAirPhiValPres, ?_⟩
  · -- env_ty
    intro id inst hInst lane
    by_cases hDef : ∃ idx ∈ irPhis, ∃ i, expIr.insts[idx]? = some i ∧ i.dead = false ∧ i.result = id
    · rcases hDef with ⟨idx, hMem, i, hiGet, hiDead, hiRes⟩
      have hNot0 : irBb ≠ 0 := fun h0 => by
        have hd' := hNoPhiIf0 h0 idx hMem; simp only [hiGet, hiDead] at hd'; cases hd'
      have hResEq := (checkIrTypeWf_res hTypeWf hiGet hiDead).1
      have hIdxEq : idx = id := hResEq.symm.trans hiRes
      subst hIdxEq
      rw [hiGet] at hInst; cases hInst
      have hPhiP := hIrPhisArePhi idx hMem; rw [hiGet] at hPhiP
      rcases hPhiP with hd' | ⟨inc, hp⟩
      · rw [hiDead] at hd'; cases hd'
      · rcases hPred hNot0 with ⟨pbb, hpbb, hpMap, hpSucc⟩
        rcases hPhiEdgeMem idx hMem inst inc hiGet hiDead hp pbb hpbb hpMap hpSucc with ⟨irV, hFind, _⟩
        have hValEq := evalIrBlock_phi_value O mm expIr env prevIrBb irSt irPhis
          hIrPhisArePhi hPhiDisjIr idx hMem inst inc hiGet hiDead hp irV hFind
        rw [hiRes] at hValEq; rw [hValEq]
        rcases Option.map_eq_some_iff.mp hFind with ⟨pair, hfp, hsnd⟩
        have hPayOk := (checkIrTypeWf_res hTypeWf hiGet hiDead).2
        unfold instPayloadTypeOk at hPayOk; simp only [hp, List.all_eq_true] at hPayOk
        have hCompat := hPayOk pair (List.mem_of_find?_eq_some hfp)
        rw [hsnd] at hCompat
        cases hv : expIr.insts[irV]? with
        | none => rw [hSim.dom_empty irV hv]; simp [List.getD, svalHasScalar]
        | some vInst =>
          have hSc : irScalarOf expIr irV = vInst.ty.scalar := by simp [irScalarOf, hv]
          rw [hSc] at hCompat; exact svalHasScalar_compat hCompat (hSim.env_ty irV vInst hv lane)
    · have hNot : ∀ idx ∈ irPhis, match expIr.insts[idx]? with
          | some i => i.dead = true ∨ i.result ≠ id | none => True := fun idx hm =>
        match hi : expIr.insts[idx]? with
        | none => trivial
        | some i => match hd : i.dead with
          | true => Or.inl hd
          | false => Or.inr fun heq => hDef ⟨idx, hm, i, hi, hd, heq⟩
      rw [hIrPhiPres.2.2.2 id hNot]; exact hSim.env_ty id inst hInst lane
  · -- dom_empty
    intro id hNone
    have hNot : ∀ idx ∈ irPhis, match expIr.insts[idx]? with
        | some i => i.dead = true ∨ i.result ≠ id | none => True := fun idx _ =>
      match hi : expIr.insts[idx]? with
      | none => trivial
      | some i => match hd : i.dead with
        | true => Or.inl hd
        | false => Or.inr fun heq => by
          have hr := (checkIrTypeWf_res hTypeWf hi hd).1
          rw [heq] at hr; rw [hr] at hNone; rw [hNone] at hi; cases hi
    rw [hIrPhiPres.2.2.2 id hNot]; exact hSim.dom_empty id hNone
  · -- len_avail
    intro id hmem
    rcases mem_dedupAdd hmem with hIn | hPD
    · rcases hSim.len_edge id (hInEdgeOfAvail id hIn) with ⟨inst, hGet, hLen⟩
      refine ⟨inst, hGet, ?_⟩; rw [hIrPhiPres.2.2.2 id (hNotOvwOfIn id hIn)]; exact hLen
    · rw [defsOfList, List.mem_filterMap] at hPD
      rcases hPD with ⟨idx, hMem, hRes⟩
      cases hi : expIr.insts[idx]? with
      | none => simp [hi] at hRes
      | some inst =>
        cases hd : inst.dead with
        | true => simp [hi, hd] at hRes
        | false =>
          have hPhiP := hIrPhisArePhi idx hMem; rw [hi] at hPhiP
          rcases hPhiP with hd' | ⟨inc, hp⟩
          · rw [hd] at hd'; cases hd'
          · simp only [hi, hd, Bool.false_eq_true, ↓reduceIte, hp, Option.some.injEq] at hRes
            subst hRes
            have hNot0 : irBb ≠ 0 := fun h0 => by
              have hd' := hNoPhiIf0 h0 idx hMem; simp only [hi, hd] at hd'; cases hd'
            rcases hPred hNot0 with ⟨pbb, hpbb, hpMap, hpSucc⟩
            rcases hPhiEdgeMem idx hMem inst inc hi hd hp pbb hpbb hpMap hpSucc with ⟨irV, hFind, hIrVIn⟩
            have hValEq := evalIrBlock_phi_value O mm expIr env prevIrBb irSt irPhis
              hIrPhisArePhi hPhiDisjIr idx hMem inst inc hi hd hp irV hFind
            rcases hSim.len_edge irV hIrVIn with ⟨vi, hvi, hvLen⟩
            rcases Option.map_eq_some_iff.mp hFind with ⟨pair, hfp, hsnd⟩
            have hLnAt := (checkIrLaneWf_at hLaneWf hi hd).2
            unfold checkIrInstLaneWf at hLnAt; simp only [hp, List.all_eq_true] at hLnAt
            have hEqL := beq_iff_eq.mp (hLnAt pair (List.mem_of_find?_eq_some hfp))
            rw [hsnd] at hEqL
            dsimp only [irLanes] at hEqL
            rw [hvi, Option.map_some, Option.map_some, Option.getD_some] at hEqL
            refine ⟨inst, by rwa [(checkIrTypeWf_res hTypeWf hi hd).1], ?_⟩
            rw [hValEq, hvLen, hEqL]
  · -- closed_edge
    intro id hmem hCl hist
    rcases mem_dedupAdd hmem with hIn | hPD
    · have hNot := hNotOvwOfIn id hIn
      rw [hIrPhiPres.2.2.2 id hNot]
      rw [evalSymV_closed_congr O mm env _ irSt.vals hist hist _ (by
        unfold seedSymForIr
        cases hs : seedSymForIr? expIr air w id with
        | none => unfold isClosedIrSeed at hCl; rw [hs] at hCl; cases hCl
        | some cs => exact symVClosed_seedSymForIr expIr air w id cs hs)]
      exact hSim.closed_edge id (hInEdgeOfAvail id hIn) hCl hist
    · rw [defsOfList, List.mem_filterMap] at hPD
      rcases hPD with ⟨idx, hMem, hRes⟩
      cases hi : expIr.insts[idx]? with
      | none => simp [hi] at hRes
      | some inst =>
        cases hd : inst.dead with
        | true => simp [hi, hd] at hRes
        | false =>
          have hPhiP := hIrPhisArePhi idx hMem; rw [hi] at hPhiP
          rcases hPhiP with hd' | ⟨_, hp⟩
          · rw [hd] at hd'; cases hd'
          · simp only [hi, hd, Bool.false_eq_true, ↓reduceIte, hp, Option.some.injEq] at hRes
            subst hRes
            have hResEq := (checkIrTypeWf_res hTypeWf hi hd).1
            unfold isClosedIrSeed seedSymForIr? at hCl
            simp only [hResEq, hi, hp] at hCl; cases hCl
  · -- val_match
    intro id hmem airId hMap
    rcases mem_dedupAdd hmem with hIn | hPD
    · have hNotAir : ∀ p ∈ airPhis, p.result ≠ some airId := by
        intro p hp hEq
        have hGe := (hFreshAt p (splitAirPhis_phi_mem airInsts airPhis airBody hAirSplit p hp) airId hEq).1
        unfold checkAirNoClobber at hNoClob
        simp only [List.all_eq_true] at hNoClob
        have h1 := hNoClob p (splitAirPhis_phi_mem airInsts airPhis airBody hAirSplit p hp)
        simp only [hEq, Bool.not_eq_true'] at h1
        have hMemL : airId ∈ (avail.getD irBb []).filterMap fun x =>
            match w.valMap[x]?.join with
            | some aid => if aid ≥ airParamEnd air then some aid else none
            | none => none :=
          List.mem_filterMap.mpr ⟨id, hIn, by simp [hMap, hGe]⟩
        exact Bool.noConfusion ((List.contains_iff_mem.mpr hMemL).symm.trans h1)
      rw [hAirPhiValPres airId hNotAir, hIrPhiPres.2.2.2 id (hNotOvwOfIn id hIn)]
      exact hSim.val_match id (hInEdgeOfAvail id hIn) airId hMap
    · rw [defsOfList, List.mem_filterMap] at hPD
      rcases hPD with ⟨idx, hMem, hRes⟩
      cases hi : expIr.insts[idx]? with
      | none => simp [hi] at hRes
      | some inst =>
        cases hd : inst.dead with
        | true => simp [hi, hd] at hRes
        | false =>
          have hPhiP := hIrPhisArePhi idx hMem; rw [hi] at hPhiP
          rcases hPhiP with hd' | ⟨irInc, hp⟩
          · rw [hd] at hd'; cases hd'
          · simp only [hi, hd, Bool.false_eq_true, ↓reduceIte, hp, Option.some.injEq] at hRes
            subst hRes
            have hPM := hPhiAllMatch idx hMem
            simp only [hi, hd, Bool.false_eq_true, ↓reduceIte, hp, hMap, Bool.and_eq_true] at hPM
            cases hAF : airPhis.find? (fun ai => ai.result == some airId) with
            | none => simp [hAF] at hPM
            | some ai =>
              simp only [hAF] at hPM
              cases hAop : ai.op with
              | phi airInc =>
                simp only [hAop, List.all_eq_true] at hPM
                have hNot0 : irBb ≠ 0 := fun h0 => by
                  have hd' := hNoPhiIf0 h0 idx hMem; simp only [hi, hd] at hd'; cases hd'
                rcases hPred hNot0 with ⟨pbb, hpbb, hpMap, hpSucc⟩
                rcases hPhiEdgeMem idx hMem inst irInc hi hd hp pbb hpbb hpMap hpSucc with ⟨irV, hIrFind, hIrVIn⟩
                have hEdge := hPM.2 prevIrBb (List.mem_range.mpr (getElem?_lt_size hpbb))
                simp only [hpMap, hpbb, hpSucc, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hEdge
                rcases Option.map_eq_some_iff.mp hIrFind with ⟨irPair, hIrF, hSnd⟩
                simp only [hIrF] at hEdge
                cases hAirF : airInc.find? (fun e => e.2 == prevEmitBb) with
                | none => simp [hAirF] at hEdge
                | some airPair =>
                  simp only [hAirF, Bool.and_eq_true, beq_iff_eq] at hEdge
                  rw [hSnd] at hEdge
                  have hIrV := evalIrBlock_phi_value O mm expIr env prevIrBb irSt irPhis
                    hIrPhisArePhi hPhiDisjIr idx hMem inst irInc hi hd hp irV hIrFind
                  rcases evalAirBlock_phi_value O mm air.isVs env prevEmitBb airPhis airSt
                      hAirPhisArePhi hPhiDisjAir ai (List.mem_of_find?_eq_some hAF)
                      airId airInc airPair.1 (beq_iff_eq.mp (by simpa using List.find?_some hAF)) hAop
                      (by simp [hAirF]) with ⟨airSt2, hAE2, hAV2⟩
                  rw [hAirPhiEq] at hAE2; cases hAE2
                  rw [hIrV, hAV2]
                  have hPreV := hSim.val_match irV hIrVIn airPair.1 hEdge.1.1
                  rw [hPreV, hEdge.1.2]
              | _ => simp [hAop] at hPM
  · -- vlk_ok
    intro id lane
    by_cases hDef : ∃ idx ∈ irPhis, ∃ i, expIr.insts[idx]? = some i ∧ i.dead = false ∧ i.result = id
    · rcases hDef with ⟨idx, hMem, i, hiGet, hiDead, hiRes⟩
      have hNot0 : irBb ≠ 0 := fun h0 => by
        have hd' := hNoPhiIf0 h0 idx hMem; simp only [hiGet, hiDead] at hd'; cases hd'
      have hPhiP := hIrPhisArePhi idx hMem; rw [hiGet] at hPhiP
      rcases hPhiP with hd' | ⟨inc, hp⟩
      · rw [hiDead] at hd'; cases hd'
      · rcases hPred hNot0 with ⟨pbb, hpbb, hpMap, hpSucc⟩
        rcases hPhiEdgeMem idx hMem i inc hiGet hiDead hp pbb hpbb hpMap hpSucc with ⟨irV, hFind, hIn2⟩
        have hValEq := evalIrBlock_phi_value O mm expIr env prevIrBb irSt irPhis
          hIrPhisArePhi hPhiDisjIr idx hMem i inc hiGet hiDead hp irV hFind
        rw [hiRes] at hValEq; rw [hValEq]
        by_cases hL : lane < i.ty.lanes
        · have hVC := hVlkPhi idx hMem
          simp only [hiGet, hiDead, Bool.false_eq_true, ↓reduceIte, hp, List.all_eq_true] at hVC
          have hVL := hVC lane (List.mem_range.mpr hL)
          rcases Option.map_eq_some_iff.mp hFind with ⟨pair, hfp, hsnd⟩
          have hPrev := hSim.vlk_ok irV lane
          rw [hiRes] at hVL
          have hCov := (vlkCovers_iff (vlk irV lane) (vlk id lane)).mp
            (by
              have := hVL pair (List.mem_of_find?_eq_some hfp)
              rwa [hsnd] at this)
          refine ⟨fun h1 => hPrev.1 (Nat.le_trans h1 hCov.1),
                  fun h2 => hPrev.2.1 (Nat.le_trans h2 hCov.1),
                  fun hu => hPrev.2.2.1 (hCov.2.1 hu),
                  fun ha => hPrev.2.2.2 (hCov.2.2 ha)⟩
        · rcases hSim.len_edge irV hIn2 with ⟨vi, hvi, hvLen⟩
          rcases Option.map_eq_some_iff.mp hFind with ⟨pair, hfp, hsnd⟩
          have hLnAt := (checkIrLaneWf_at hLaneWf hiGet hiDead).2
          unfold checkIrInstLaneWf at hLnAt; simp only [hp, List.all_eq_true] at hLnAt
          have hEqL := beq_iff_eq.mp (hLnAt pair (List.mem_of_find?_eq_some hfp))
          rw [hsnd] at hEqL
          dsimp only [irLanes] at hEqL
          rw [hvi, Option.map_some, Option.map_some, Option.getD_some] at hEqL
          have hNone : (irSt.vals irV).getD lane .vUndef = .vUndef := by
            simp [List.getD, List.getElem?_eq_none (by omega : (irSt.vals irV).length ≤ lane)]
          rw [hNone]; exact ⟨fun _ => trivial, fun _ => trivial, fun _ => trivial, fun _ => trivial⟩
    · have hNot : ∀ idx ∈ irPhis, match expIr.insts[idx]? with
          | some i => i.dead = true ∨ i.result ≠ id | none => True := fun idx hm =>
        match hi : expIr.insts[idx]? with
        | none => trivial
        | some i => match hd : i.dead with
          | true => Or.inl hd
          | false => Or.inr fun heq => hDef ⟨idx, hm, i, hi, hd, heq⟩
      rw [hIrPhiPres.2.2.2 id hNot]; exact hSim.vlk_ok id lane

private theorem validateBlock_seeds_match (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (expIr : IrModule) (air : AirModule) (w : TranslationWitness)
    (aAfterPhi : List Nat) (irBb : Nat)
    (irStPhi irStPhi0 : IrExecState) (airStPhi airStPhi0 : AirExecState)
    (hEnv : envWellTyped O expIr.toCfg env)
    (hAirInLen : ∀ iid kt lanes dt, AirParamRole.input iid kt lanes dt ∈ air.params.toList →
      (env.inputVal iid).length = lanes)
    (hIrPhiEq0 : irStPhi0.vals = irStPhi.vals ∧ irStPhi0.scratches = irStPhi.scratches ∧ irStPhi0.outputs = irStPhi.outputs)
    (hAirPhiEq0 : airStPhi0.vals = airStPhi.vals ∧ airStPhi0.scratches = airStPhi.scratches)
    (hIrPhiEnvTy : irEnvWellTyped expIr irStPhi.vals)
    (hIrPhiDom : ∀ id, expIr.insts[id]? = none → irStPhi.vals id = [])
    (hIrPhiLen : ∀ id ∈ aAfterPhi, ∃ inst, expIr.insts[id]? = some inst ∧ (irStPhi.vals id).length = inst.ty.lanes)
    (hIrPhiClosed : ∀ id ∈ aAfterPhi, isClosedIrSeed expIr air w id = true →
      ∀ hist, irStPhi.vals id = evalSymV O mm env irStPhi.vals hist (seedSymForIr expIr air w id))
    (hPhiMatch : ∀ id ∈ aAfterPhi, ∀ airId, w.valMap[id]?.join = some airId →
      airStPhi.vals airId = .vec (packLanes (effectiveMask expIr w id) (irStPhi.vals id)))
    (hBase : ∀ id, id < airParamEnd air → airStPhi.vals id = (initAirState air env).vals id)
    (hAuxA : irBb ≠ 0 → ∀ sid aid, w.scratchAllocaIds[sid]?.join = some aid → airStPhi.vals aid = .ptr (.scratch sid 0 false))
    (hAuxS : irBb ≠ 0 → ∀ s rid, w.rawStreamBaseIds[s]?.join = some rid → airStPhi.vals rid = .vec [.vI32 (evalRawStreamBase expIr.toCfg env s)])
    (hAuxF : irBb ≠ 0 → ∀ (s fid : Nat) (sd : IrSamplerInfo), w.fetch4OfsIds[s]?.join = some fid → expIr.samplers[s]? = some sd →
      airStPhi.vals fid = .vec [
        .vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texWidth sd.index sd.isDepth))),
        .vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texHeight sd.index sd.isDepth)))])
    (hScEq : ∀ sid idx, airStPhi.scratches sid idx = irStPhi.scratches sid idx)
    (hScLen : ∀ sid idx, (irStPhi.scratches sid idx).length = 4)
    (hScF32 : ∀ sid idx lane, svalHasScalar .float32 ((irStPhi.scratches sid idx).getD lane .vUndef))
    (hOuts : irStPhi.outputs = [])
    (hIrDisc0 : irStPhi0.discarded = false) (hAirDisc0 : airStPhi0.discarded = false) :
    let inTy := airInScalarOf air.isVs air.params
    let varTy := fun (id : Nat) => (expIr.insts[id]?.map (·.ty)).map ValueType.scalar
    let irSeed := buildIrSeed expIr air w aAfterPhi
    let airSeed := buildAirSeed mm expIr air w (irBb == 0) aAfterPhi
    irStateSim O mm env expIr irStPhi0.vals irStPhi0.scratches (initSymIrState irSeed) irStPhi0 ∧
    airStateMatch O mm env irStPhi0.vals irStPhi0.scratches expIr.isVs expIr.maxConstIdx inTy varTy
      { vals := airSeed, scratchLog := [], term := .missing, discarded := false, ok := true }
      (.cont airStPhi0) := by
  constructor
  · refine ⟨trivial, ?_, ?_, fun _ _ => rfl, ?_, ?_, ?_, ?_, (fun _ h => by cases h),
            (hIrPhiEq0.2.2.trans hOuts).symm, hIrDisc0.symm⟩
    · intro id sv hLk
      unfold symIrLookup initSymIrState buildIrSeed at hLk
      rcases Option.map_eq_some_iff.mp hLk with ⟨_, hfp, hsnd⟩
      rcases List.mem_map.mp (List.mem_of_find?_eq_some hfp) with ⟨x, _, rfl⟩
      subst hsnd; exact symVWf_seedSymInBlock expIr air w 0 aAfterPhi x
    · intro id sv hLk
      unfold symIrLookup initSymIrState buildIrSeed at hLk
      rcases Option.map_eq_some_iff.mp hLk with ⟨_, hfp, hsnd⟩
      rcases List.mem_map.mp (List.mem_of_find?_eq_some hfp) with ⟨x, hx, rfl⟩
      have hxeq : x = id := by simpa using List.find?_some hfp
      dsimp only at hsnd; subst hxeq; subst hsnd
      rw [hIrPhiEq0.1]
      exact evalSymV_seedSymInBlock O mm env expIr air w aAfterPhi irStPhi.vals airStPhi.vals
        (evalScratchHistory O mm env irStPhi.vals irStPhi0.scratches
          (initSymIrState (buildIrSeed expIr air w aAfterPhi)).scratchLog).2
        hIrPhiLen hIrPhiClosed hPhiMatch
        (fun aid sv hLk => by
          have hC := evalAirInit_sym_match O mm env irStPhi.vals
            (evalScratchHistory O mm env irStPhi.vals irStPhi0.scratches
              (initSymIrState (buildIrSeed expIr air w aAfterPhi)).scratchLog).2
            air aid sv hLk expIr.toCfg hEnv hAirInLen
          have hLt := symAirLookup_init_lt air aid sv hLk
          rw [hBase aid hLt]; exact hC.2.2) x hx
    · intro sid idx; rw [hIrPhiEq0.2.1]; exact hScLen sid idx
    · intro sid idx lane; rw [hIrPhiEq0.2.1]; exact hScF32 sid idx lane
    · rw [hIrPhiEq0.1]; exact hIrPhiEnvTy
    · intro id hNone; rw [hIrPhiEq0.1]; exact hIrPhiDom id hNone
  · refine ⟨trivial, trivial, ?_, airStPhi0, rfl, ?_, ?_, ?_, hAirDisc0⟩
    · intro id sv hLk
      rcases symAir_split3 hLk with hInit | hAux | hIrP
      · have hC := evalAirInit_sym_match O mm env irStPhi0.vals (fun _ _ _ => []) air id sv hInit expIr.toCfg hEnv hAirInLen
        have hBank : symValBankOk mm expIr.isVs expIr.maxConstIdx sv := by
          unfold initAirSeedSymVals at hInit
          rcases symAir_split3 hInit with hg | hc | hp
          · unfold symAirLookup? at hg
            rcases Option.map_eq_some_iff.mp hg with ⟨p, hfg, hsnd⟩
            rcases List.mem_filterMap.mp (List.mem_of_find?_eq_some hfg) with ⟨i, _, himg⟩
            cases hgi : air.globals[i]? with
            | none => simp [hgi] at himg
            | some o => cases o <;> simp [hgi] at himg; subst himg; subst hsnd; trivial
          · unfold symAirLookup? at hc
            rcases Option.map_eq_some_iff.mp hc with ⟨p, hfc, hsnd⟩
            rcases List.mem_map.mp (List.mem_of_find?_eq_some hfc) with ⟨_, _, rfl⟩
            subst hsnd; trivial
          · unfold symAirLookup? at hp
            rcases Option.map_eq_some_iff.mp hp with ⟨p, hfp, hsnd⟩
            rcases List.mem_filterMap.mp (List.mem_of_find?_eq_some hfp) with ⟨i, _, himg⟩
            cases hpi : air.params[i]? with
            | none => simp [hpi] at himg
            | some role =>
              simp only [hpi, Option.some.injEq] at himg; subst himg; subst hsnd
              cases role <;> trivial
        exact ⟨hC.1, hBank⟩
      · cases he : (irBb == 0) with
        | true => simp [buildAuxAirSeeds, he, symAirLookup?] at hAux
        | false =>
          have hne : irBb ≠ 0 := fun h0 => by subst h0; cases he
          simp only [he] at hAux
          have hA := evalAuxSeed_match O mm env expIr air w hEnv irStPhi0.vals (fun _ _ _ => []) airStPhi0
            (fun sid aid h => by rw [hAirPhiEq0.1]; exact hAuxA hne sid aid h)
            (fun s rid h => by rw [hAirPhiEq0.1]; exact hAuxS hne s rid h)
            (fun s fid sd h hsd => by rw [hAirPhiEq0.1]; exact hAuxF hne s fid sd h hsd) id sv hAux
          have hBank : symValBankOk mm expIr.isVs expIr.maxConstIdx sv := by
            unfold buildAuxAirSeeds at hAux
            simp only [Bool.false_eq_true, ↓reduceIte] at hAux
            rcases symAir_split3 hAux with ha | hb | hf
            · unfold symAirLookup? at ha
              rcases Option.map_eq_some_iff.mp ha with ⟨p, hfa, hsnd⟩
              rcases List.mem_filterMap.mp (List.mem_of_find?_eq_some hfa) with ⟨sid, _, himg⟩
              cases ho : w.scratchAllocaIds[sid]?.join with
              | none => simp [ho] at himg
              | some aid => simp only [ho, Option.map_some, Option.some.injEq] at himg; subst himg; subst hsnd; trivial
            · unfold symAirLookup? at hb
              rcases Option.map_eq_some_iff.mp hb with ⟨p, hfb, hsnd⟩
              rcases List.mem_filterMap.mp (List.mem_of_find?_eq_some hfb) with ⟨s, _, himg⟩
              cases ho : w.rawStreamBaseIds[s]?.join with
              | none => simp [ho] at himg
              | some rid => simp only [ho, Option.map_some, Option.some.injEq] at himg; subst himg; subst hsnd; trivial
            · unfold symAirLookup? at hf
              rcases Option.map_eq_some_iff.mp hf with ⟨p, hff, hsnd⟩
              rcases List.mem_filterMap.mp (List.mem_of_find?_eq_some hff) with ⟨s, _, himg⟩
              cases ho : w.fetch4OfsIds[s]?.join with
              | none => simp [ho] at himg
              | some fid =>
                cases hsd : expIr.samplers[s]? with
                | none => simp [ho, hsd] at himg
                | some sd => simp only [ho, hsd, Option.some.injEq] at himg; subst himg; subst hsnd; trivial
          exact ⟨hA.1, hBank⟩
      · unfold symAirLookup? at hIrP
        rcases Option.map_eq_some_iff.mp hIrP with ⟨_, hfp, hsnd⟩
        rcases List.mem_filterMap.mp (List.mem_of_find?_eq_some hfp) with ⟨x, _, himg⟩
        cases hopt : w.valMap[x]?.join with
        | none => simp [hopt] at himg
        | some aid =>
          simp only [hopt] at himg
          split at himg <;> try cases himg
          subst hsnd; exact ⟨symVWf_packLanesSym 0 _ _ (symVWf_seedSymForIr expIr air w 0 x), trivial⟩
    · intro id sv hLk
      rcases symAir_split3 hLk with hInit | hAux | hIrP
      · have hC := evalAirInit_sym_match O mm env irStPhi0.vals
          (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches []).2 air id sv hInit expIr.toCfg hEnv hAirInLen
        have hLt := symAirLookup_init_lt air id sv hInit
        rw [hAirPhiEq0.1, hBase id hLt]; exact hC.2.2.symm
      · cases he : (irBb == 0) with
        | true => simp [buildAuxAirSeeds, he, symAirLookup?] at hAux
        | false =>
          have hne : irBb ≠ 0 := fun h0 => by subst h0; cases he
          simp only [he] at hAux
          exact (evalAuxSeed_match O mm env expIr air w hEnv irStPhi0.vals
            (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches []).2 airStPhi0
            (fun sid aid h => by rw [hAirPhiEq0.1]; exact hAuxA hne sid aid h)
            (fun s rid h => by rw [hAirPhiEq0.1]; exact hAuxS hne s rid h)
            (fun s fid sd h hsd => by rw [hAirPhiEq0.1]; exact hAuxF hne s fid sd h hsd) id sv hAux).2.2
      · unfold symAirLookup? at hIrP
        rcases Option.map_eq_some_iff.mp hIrP with ⟨_, hfp, hsnd⟩
        rcases List.mem_filterMap.mp (List.mem_of_find?_eq_some hfp) with ⟨x, hx, himg⟩
        cases hopt : w.valMap[x]?.join with
        | none => simp [hopt] at himg
        | some aid =>
          simp only [hopt] at himg
          split at himg <;> try cases himg
          have hpred : aid = id := by simpa using List.find?_some hfp
          dsimp only at hsnd; subst hpred; subst hsnd
          rw [hAirPhiEq0.1, hPhiMatch x hx aid hopt]
          simp only [evalSymVal, evalSymV_packLanesSym, hIrPhiEq0.1]
          cases hCl : isClosedIrSeed expIr air w x with
          | true => rw [hIrPhiClosed x hx hCl _]
          | false =>
            have hNone : seedSymForIr? expIr air w x = none := by
              unfold isClosedIrSeed at hCl; cases h : seedSymForIr? expIr air w x <;> simp_all
            unfold seedSymForIr; rw [hNone]
            rcases hIrPhiLen x hx with ⟨inst, hGet, hLen⟩
            have hLn : irLanes expIr x = inst.ty.lanes := by simp [irLanes, hGet]
            rw [hLn, evalSymV_mkVarSym O mm env irStPhi.vals _ x inst.ty.lanes hLen]
    · intro sid idx; rw [hAirPhiEq0.2, hIrPhiEq0.2.1]; exact hScEq sid idx
    · intro sid idx; rw [hAirPhiEq0.2, hScEq]; exact hScLen sid idx

private theorem validateBlock_ret_step (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (expIr : IrModule) (air : AirModule) (hOutCntEq : air.outFieldCount = expIr.outFieldCount)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (symIrOuts : List (Nat × SymV)) (irOuts : List (Nat × VecVal))
    (fields : List SymV) (d0 dIr dAir : Bool)
    (hIrOutsEq : symIrOuts.map (fun e => (e.1, evalSymV O mm env irE hist e.2)) = irOuts)
    (hDiscEq : dIr = dAir)
    (hRetOk : checkExpectedRet expIr symIrOuts fields = true) :
    FinalObs.mk (finalizeIrOutputs expIr irOuts) (d0 || dIr) =
      FinalObs.mk (aggToOutputs air.outFieldCount (fields.map (evalSymV O mm env irE hist))) (d0 || dAir) := by
  have hFindFilterSelf : ∀ (xs : List (Nat × VecVal)) (k : Nat),
      (xs.filter (fun e => e.1 != k)).find? (fun e => e.1 == k) = none := by
    intro xs k; induction xs with
    | nil => rfl
    | cons x r ih =>
      simp only [List.filter_cons]
      by_cases h : x.1 = k
      · simp [h, ih]
      · simp [bne_iff_ne.mpr h, beq_false_of_ne h, ih]
  have hFindFilter : ∀ (xs : List (Nat × VecVal)) (k f0 : Nat), k ≠ f0 →
      (xs.filter (fun e => e.1 != k)).find? (fun e => e.1 == f0) =
      xs.find? (fun e => e.1 == f0) := by
    intro xs k f0 hne; induction xs with
    | nil => rfl
    | cons x rest ih =>
      simp only [List.filter_cons]
      by_cases hxk : x.1 = k
      · have hneK : (x.1 != k) = false := by simp [bne, hxk]
        have hne' : (x.1 == f0) = false := beq_false_of_ne (by omega)
        simp only [hneK, Bool.false_eq_true, ↓reduceIte, List.find?_cons, hne', ih]
      · simp only [bne_iff_ne.mpr hxk, ↓reduceIte, List.find?_cons]
        cases x.1 == f0 <;> simp [ih]
  unfold checkExpectedRet at hRetOk
  simp only [Bool.and_eq_true, beq_iff_eq, List.all_eq_true] at hRetOk
  rw [hDiscEq]; congr 1
  unfold finalizeIrOutputs aggToOutputs
  rw [hOutCntEq]
  apply List.map_congr_left
  intro f hf
  have hfLt := List.mem_range.mp hf
  have hfChk : fields.getD f [] =
      (if expIr.extraFsColorField = some f then
         [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32]
       else if expIr.extraVsPosField = some f then
         [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsOneF32]
       else ((symIrOuts.find? (fun e => e.1 == f)).map Prod.snd).getD []) :=
    decide_eq_true_eq.mp (hRetOk.2 f hf)
  have hfLtF : f < fields.length := by rw [hRetOk.1]; exact hfLt
  have hGetF : (fields.map (evalSymV O mm env irE hist)).getD f [] =
      evalSymV O mm env irE hist (fields.getD f []) := by
    simp [List.getD, List.getElem?_map, List.getElem?_eq_getElem hfLtF]
  have hMapFind : ((irOuts.find? (fun e => e.1 == f)).map Prod.snd).getD [] =
      evalSymV O mm env irE hist (((symIrOuts.find? (fun e => e.1 == f)).map Prod.snd).getD []) := by
    rw [← hIrOutsEq]
    have hfm := find_fst_eq_map (fun k => k == f) (evalSymV O mm env irE hist) symIrOuts
    rw [hfm]
    cases symIrOuts.find? (fun e => e.1 == f) <;> rfl
  congr 1; rw [hGetF, hfChk]
  cases expIr.extraFsColorField with
  | some cf =>
    by_cases hfc : cf = f
    · subst f
      rw [ite_eq_left rfl]
      simp only [find?_append_opt, hFindFilterSelf, List.find?_cons,
                 beq_self_eq_true, Option.map_some, Option.getD_some]
      rfl
    · have hcfB : ¬(some cf = some f) := fun h => hfc (Option.some.inj h)
      cases expIr.extraVsPosField with
      | some pf =>
        by_cases hfp : pf = f
        · subst f
          rw [ite_eq_right hcfB, ite_eq_left rfl]
          simp only [find?_append_opt, hFindFilter _ cf pf hfc, hFindFilterSelf,
                     List.find?_cons, beq_self_eq_true,
                     Option.map_some, Option.getD_some]
          rfl
        · have hpfB : ¬(some pf = some f) := fun h => hfp (Option.some.inj h)
          rw [ite_eq_right hcfB, ite_eq_right hpfB]
          simp only [find?_append_opt, hFindFilter _ cf f hfc, hFindFilter _ pf f hfp,
                     List.find?_cons, beq_false_of_ne hfc, beq_false_of_ne hfp,
                     List.find?_nil]
          cases ho : irOuts.find? (fun e => e.1 == f) <;> rw [ho] at hMapFind <;> exact hMapFind
      | none =>
        rw [ite_eq_right hcfB, ite_eq_right (by simp)]
        simp only [find?_append_opt, hFindFilter _ cf f hfc,
                   List.find?_cons, beq_false_of_ne hfc,
                   List.find?_nil]
        cases ho : irOuts.find? (fun e => e.1 == f) <;> rw [ho] at hMapFind <;> exact hMapFind
  | none =>
    cases expIr.extraVsPosField with
    | some pf =>
      by_cases hfp : pf = f
      · subst f
        rw [ite_eq_right (by simp), ite_eq_left rfl]
        simp only [find?_append_opt, hFindFilterSelf, List.find?_cons,
                   beq_self_eq_true, Option.map_some, Option.getD_some]
        rfl
      · have hpfB : ¬(some pf = some f) := fun h => hfp (Option.some.inj h)
        rw [ite_eq_right (by simp), ite_eq_right hpfB]
        simp only [find?_append_opt, hFindFilter _ pf f hfp,
                   List.find?_cons, beq_false_of_ne hfp,
                   List.find?_nil]
        cases ho : irOuts.find? (fun e => e.1 == f) <;> rw [ho] at hMapFind <;> exact hMapFind
    | none =>
      rw [ite_eq_right (by simp), ite_eq_right (by simp)]
      exact hMapFind

private theorem validateBlock_branch_step (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (expIr : IrModule) (air : AirModule) (w : TranslationWitness)
    (avail : Array (List Nat)) (vlk : Nat → Nat → Nat)
    (irBb emitBb prevIrBb prevEmitBb tgt tgtEmit : Nat)
    (irStPhi0 irEnd : IrExecState) (airSt airStPhi0 airEnd : AirExecState)
    (airInsts airPhis airBody : List AirInst) (irBody : List Nat) (aAfterPhi : List Nat)
    (symIr : SymIrState) (symAir : SymAirState) (d0 : Bool)
    (hEnv : envWellTyped O expIr.toCfg env)
    (hSim : BlockSimInv O mm env expIr air w avail vlk prevIrBb irBb emitBb airSt_ir airSt)
    (_hAirBb : air.blocks[emitBb]? = some airInsts)
    (hAirSplit : splitAirPhis airInsts = (airPhis, airBody))
    (hAirFreshAt : ∀ ai ∈ airInsts, ∀ rid, ai.result = some rid →
      rid ≥ airParamEnd air ∧ (emitBb ≠ 0 → rid ∉ auxIdList w))
    (hAirPhiValPres : ∀ id, (∀ p ∈ airPhis, p.result ≠ some id) → airStPhi0.vals id = airSt.vals id)
    (hAirBodyEq : evalAirBlock O mm air.isVs env prevEmitBb airStPhi0 airBody = .jumped airEnd tgtEmit)
    (hTgtNonZero : tgt ≠ 0) (hTgtEmitNonZero : tgtEmit ≠ 0)
    (hTgtMap : w.irToEmitBb[tgt]?.join = some tgtEmit)
    (hTgtSub : listSubsetNat (edgeLiveVals expIr avail irBb tgt) (dedupAdd aAfterPhi (defsOfList expIr irBody)) = true)
    (hBodyLen : ∀ id ∈ dedupAdd aAfterPhi (defsOfList expIr irBody),
      ∃ i, expIr.insts[id]? = some i ∧ (irEnd.vals id).length = i.ty.lanes)
    (hIrValsEq : ∀ id sv, symIrLookup symIr.vals id = some sv →
      evalSymV O mm env irStPhi0.vals
        (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches symIr.scratchLog).2 sv = irEnd.vals id)
    (hAirValsEq : ∀ id sv, symAirLookup? symAir.vals id = some sv →
      airEnd.vals id = evalSymVal O mm env irStPhi0.vals
        (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches symAir.scratchLog).2 sv)
    (hIrScEq : ∀ sid idx,
      (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches symIr.scratchLog).2 sid symIr.scratchLog.length idx =
      irEnd.scratches sid idx)
    (hAirScEq : ∀ sid idx,
      airEnd.scratches sid idx =
      (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches symAir.scratchLog).2 sid symAir.scratchLog.length idx)
    (hScSymEq : symIr.scratchLog = symAir.scratchLog)
    (hIrScLen : ∀ sid idx, (irEnd.scratches sid idx).length = 4)
    (hIrScF32 : ∀ sid idx lane, svalHasScalar .float32 ((irEnd.scratches sid idx).getD lane .vUndef))
    (hIrTyEnd : irEnvWellTyped expIr irEnd.vals)
    (hIrDomEnd : ∀ id, expIr.insts[id]? = none → irEnd.vals id = [])
    (hIrOutsEnd : irEnd.outputs = [])
    (hIrDiscEnd : symIr.discarded = irEnd.discarded)
    (hAirDiscEnd : airEnd.discarded = symAir.discarded)
    (hDiscSymEq : symIr.discarded = symAir.discarded)
    (hEntAux : irBb = 0 → checkEntryAux mm expIr w symAir.vals = true)
    (hVlkPre : vlkSound O irStPhi0.vals vlk)
    (hVlkOob : ∀ id lane, lane ≥ irLanes expIr id → vlk id lane = 0)
    (hVlkVals : ∀ p ∈ symIr.vals, ∀ lane < irLanes expIr p.1,
      vlkCovers (certInterval vlk (p.2.getD lane sUndef)) (vlk p.1 lane) = true)
    (hIrValsPres : ∀ id, (∀ p ∈ symIr.vals, p.1 ≠ id) → irEnd.vals id = irStPhi0.vals id)
    (hTgtLive : ∀ id ∈ edgeLiveVals expIr avail irBb tgt,
      checkLiveOutVal expIr air w symIr.vals symAir.vals id = true) :
    BlockSimInv O mm env expIr air w avail vlk irBb tgt tgtEmit
      { irEnd with discarded := d0 || irEnd.discarded }
      { airEnd with discarded := d0 || airEnd.discarded } := by
  let hist := (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches symIr.scratchLog).2
  have hHistEq : (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches symAir.scratchLog).2 = hist := by
    rw [← hScSymEq]
  refine ⟨hTgtMap, ⟨fun h => absurd h hTgtNonZero, fun h => absurd h hTgtEmitNonZero⟩,
          hIrTyEnd, hIrDomEnd, ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_, hIrScLen, hIrScF32,
          fun h => absurd h hTgtNonZero, hIrOutsEnd,
          by rw [hAirDiscEnd, ← hDiscSymEq, hIrDiscEnd], ?_⟩
  · intro id hid
    exact hBodyLen id (List.contains_iff_mem.mp (List.all_eq_true.mp hTgtSub id hid))
  · intro id hid hCl hist'
    have hLv := hTgtLive id hid
    unfold checkLiveOutVal at hLv
    cases hSI : symIrLookup symIr.vals id with
    | none => simp [hSI] at hLv
    | some irV =>
      simp only [hSI, hCl, ↓reduceIte, Bool.and_eq_true, decide_eq_true_eq] at hLv
      have h1 := hIrValsEq id irV hSI
      rw [← h1, hLv.1]
      exact evalSymV_closed_congr O mm env irStPhi0.vals irEnd.vals hist hist' _ (by
        unfold seedSymForIr
        cases hs : seedSymForIr? expIr air w id with
        | none => unfold isClosedIrSeed at hCl; rw [hs] at hCl; cases hCl
        | some cs => exact symVClosed_seedSymForIr expIr air w id cs hs)
  · intro id hid airId hMap
    have hLv := hTgtLive id hid
    unfold checkLiveOutVal at hLv; simp only [hMap] at hLv
    cases hSI : symIrLookup symIr.vals id with
    | none => simp [hSI] at hLv
    | some irV =>
      cases hSA : symAirLookup? symAir.vals airId with
      | none => simp [hSI, hSA] at hLv
      | some sv =>
        cases sv with
        | vec airV =>
          simp only [hSI, hSA, Bool.and_eq_true, decide_eq_true_eq] at hLv
          have h1 := hAirValsEq airId (.vec airV) hSA
          have h2 := hIrValsEq id irV hSI
          rw [h1, hHistEq, hLv.2, evalSymVal, evalSymV_packLanesSym, h2]
        | agg _ | ptr _ => simp [hSI, hSA] at hLv
  · intro id hlt
    have hBody := evalAirBlock_preserves_val O mm air.isVs env prevEmitBb id airBody airStPhi0
      (fun ai hai hEq => Nat.not_lt_of_ge (hAirFreshAt ai (splitAirPhis_body_mem airInsts airPhis airBody hAirSplit ai hai) id hEq).1 hlt)
    rw [hAirBodyEq] at hBody
    rw [hBody, hAirPhiValPres id (fun p hp hEq =>
      Nat.not_lt_of_ge (hAirFreshAt p (splitAirPhis_phi_mem airInsts airPhis airBody hAirSplit p hp) id hEq).1 hlt)]
    exact hSim.base_vals id hlt
  · intro _ sid aid h
    by_cases h0 : irBb = 0
    · have hE := hEntAux h0
      unfold checkEntryAux at hE
      have hA := List.all_eq_true.mp (Bool.and_eq_true _ _ |>.mp (Bool.and_eq_true _ _ |>.mp hE).1).1 sid
        (List.mem_range.mpr (by
          cases h1 : w.scratchAllocaIds[sid]? with
          | none => simp [h1] at h
          | some _ => exact getElem?_lt_size h1))
      simp only [h, decide_eq_true_eq] at hA
      exact (hAirValsEq aid (.ptr (.scratch sid (sI32 0))) hA).trans rfl
    · have hEne : emitBb ≠ 0 := fun he => h0 (hSim.entry_iff.mpr he)
      have hNotAux := fun ai hAi hEq =>
        (hAirFreshAt ai hAi aid hEq).2 hEne (aux_mem_list (Or.inl ⟨sid, h⟩))
      have hBody := evalAirBlock_preserves_val O mm air.isVs env prevEmitBb aid airBody airStPhi0
        (fun ai hai => hNotAux ai (splitAirPhis_body_mem airInsts airPhis airBody hAirSplit ai hai))
      rw [hAirBodyEq] at hBody
      rw [hBody, hAirPhiValPres aid (fun p hp =>
        hNotAux p (splitAirPhis_phi_mem airInsts airPhis airBody hAirSplit p hp))]
      exact hSim.aux_alloca h0 sid aid h
  · intro _ s rid h
    by_cases h0 : irBb = 0
    · have hE := hEntAux h0
      unfold checkEntryAux at hE
      have hS := List.all_eq_true.mp (Bool.and_eq_true _ _ |>.mp (Bool.and_eq_true _ _ |>.mp hE).1).2 s
        (List.mem_range.mpr (by
          cases h1 : w.rawStreamBaseIds[s]? with
          | none => simp [h1] at h
          | some _ => exact getElem?_lt_size h1))
      simp only [h, decide_eq_true_eq] at hS
      exact (hAirValsEq rid (.vec [symRawStreamBase mm expIr.toCfg s]) hS).trans (by
        simp [evalSymVal, evalSymV, evalSymS_symRawStreamBase O mm env irStPhi0.vals _ expIr.toCfg s hEnv.2.2.1])
    · have hEne : emitBb ≠ 0 := fun he => h0 (hSim.entry_iff.mpr he)
      have hNotAux := fun ai hAi hEq =>
        (hAirFreshAt ai hAi rid hEq).2 hEne (aux_mem_list (Or.inr (Or.inl ⟨s, h⟩)))
      have hBody := evalAirBlock_preserves_val O mm air.isVs env prevEmitBb rid airBody airStPhi0
        (fun ai hai => hNotAux ai (splitAirPhis_body_mem airInsts airPhis airBody hAirSplit ai hai))
      rw [hAirBodyEq] at hBody
      rw [hBody, hAirPhiValPres rid (fun p hp =>
        hNotAux p (splitAirPhis_phi_mem airInsts airPhis airBody hAirSplit p hp))]
      exact hSim.aux_stream h0 s rid h
  · intro _ s fid sd h hsd
    by_cases h0 : irBb = 0
    · have hE := hEntAux h0
      unfold checkEntryAux at hE
      have hF := List.all_eq_true.mp (Bool.and_eq_true _ _ |>.mp hE).2 s
        (List.mem_range.mpr (by
          cases h1 : w.fetch4OfsIds[s]? with
          | none => simp [h1] at h
          | some _ => exact getElem?_lt_size h1))
      simp only [h, hsd, decide_eq_true_eq] at hF
      exact (hAirValsEq fid (.vec (mkFetch4OfsSym mm sd)) hF).trans rfl
    · have hEne : emitBb ≠ 0 := fun he => h0 (hSim.entry_iff.mpr he)
      have hNotAux := fun ai hAi hEq =>
        (hAirFreshAt ai hAi fid hEq).2 hEne (aux_mem_list (Or.inr (Or.inr ⟨s, h⟩)))
      have hBody := evalAirBlock_preserves_val O mm air.isVs env prevEmitBb fid airBody airStPhi0
        (fun ai hai => hNotAux ai (splitAirPhis_body_mem airInsts airPhis airBody hAirSplit ai hai))
      rw [hAirBodyEq] at hBody
      rw [hBody, hAirPhiValPres fid (fun p hp =>
        hNotAux p (splitAirPhis_phi_mem airInsts airPhis airBody hAirSplit p hp))]
      exact hSim.aux_fetch4 h0 s fid sd h hsd
  · intro sid idx; rw [hAirScEq, ← hScSymEq, hIrScEq]
  · intro id lane
    cases hLk : symIrLookup symIr.vals id with
    | none =>
      have hNot : ∀ p ∈ symIr.vals, p.1 ≠ id := fun p hp heq => by
        unfold symIrLookup at hLk
        cases hf : symIr.vals.find? (fun e => e.1 == id) with
        | none =>
          have hNo := List.find?_eq_none.mp hf p hp
          simp [heq] at hNo
        | some _ => simp [hf] at hLk
      rw [hIrValsPres id hNot]; exact hVlkPre id lane
    | some sv =>
      rcases Option.map_eq_some_iff.mp hLk with ⟨pair, hfp, hsnd⟩
      have hMem := List.mem_of_find?_eq_some hfp
      have hId : pair.1 = id := by simpa using List.find?_some hfp
      have hEval := hIrValsEq id sv hLk
      have hS := evalSymS_getD_map O mm env irStPhi0.vals hist sv lane
      rw [hEval] at hS
      by_cases hLn : lane < irLanes expIr id
      · have hVC := (vlkCovers_iff _ _).mp (hVlkVals pair hMem lane (by rwa [hId]))
        rw [hId, hsnd] at hVC
        cases hV : (irEnd.vals id).getD lane .vUndef with
        | vF32 x =>
          rw [hV] at hS
          have hCL := certInterval_sound O hL mm env irStPhi0.vals hist vlk hVlkPre
            (sv.getD lane sUndef) x hS.symm
          refine ⟨fun h1 => hCL.1 (Nat.le_trans h1 hVC.1),
                  fun h2 => hCL.2.1 (by have := vlkLb_le_two (certInterval vlk (sv.getD lane sUndef)); omega),
                  fun hu => hCL.2.2.1 (hVC.2.1 hu),
                  fun ha => hCL.2.2.2 (hVC.2.2 ha)⟩
        | _ => exact ⟨fun _ => trivial, fun _ => trivial, fun _ => trivial, fun _ => trivial⟩
      · have hZ := hVlkOob id lane (by omega)
        rw [hZ]
        refine ⟨fun h => by simp [vlkLb] at h, fun h => by simp [vlkLb] at h,
                fun h => by simp [vlkUbLe1] at h, fun h => by simp [vlkAbsGe1e3] at h⟩

/-- Multi-step end-to-end simulation for `validateExpIrToAir`. -/
theorem validateExpIrToAir_step_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (expIr : IrModule) (air : AirModule) (w : TranslationWitness)
    (hEnv : envWellTyped O expIr.toCfg env)
    (hInLen : ∀ iid info, expIr.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes)
    (hAirInLen : ∀ iid kt lanes dt, AirParamRole.input iid kt lanes dt ∈ air.params.toList →
      (env.inputVal iid).length = lanes)
    (hVal : validateExpIrToAir mm expIr air w = true) :
    ∀ (fuel prevIrBb irBb prevEmitBb emitBb : Nat) (irSt : IrExecState) (airSt : AirExecState) (obs : FinalObs),
      BlockSimInv O mm env expIr air w (computeAvailIn expIr w) (computeVlk expIr) prevIrBb irBb emitBb irSt airSt →
      (irBb ≠ 0 → ∃ pbb, expIr.blocks[prevIrBb]? = some pbb ∧
        w.irToEmitBb[prevIrBb]?.join = some prevEmitBb ∧
        (irTermSuccs pbb.term).contains irBb = true) →
      evalIrFrom O mm expIr env fuel irBb prevIrBb irSt = .done obs →
      evalAirFrom O mm air env fuel emitBb prevEmitBb airSt = .done obs := by
  unfold validateExpIrToAir at hVal
  cases hRes : validateExpIrToAirWithReason mm expIr air w with
  | error _ => rw [hRes] at hVal; cases hVal
  | ok u =>
    cases u
    unfold validateExpIrToAirWithReason at hRes
    have hBool : ∀ (b : Bool) (e : String) (x : Except String Unit),
        (if b then .error e else x) = .ok () → b = false ∧ x = .ok () := by
      intro b e x h; cases b <;> simp at h; exact ⟨rfl, h⟩
    have ⟨_, hRes⟩ := hBool _ _ _ hRes
    have ⟨hStageF, hRes⟩ := hBool _ _ _ hRes
    have ⟨hOutCntF, hRes⟩ := hBool _ _ _ hRes
    have ⟨_, hRes⟩ := hBool _ _ _ hRes
    have ⟨hTyWfF, hRes⟩ := hBool _ _ _ hRes
    have ⟨hLnWfF, hRes⟩ := hBool _ _ _ hRes
    have ⟨hNoOutF, hRes⟩ := hBool _ _ _ hRes
    have ⟨_, hRes⟩ := hBool _ _ _ hRes
    have ⟨_, hRes⟩ := hBool _ _ _ hRes
    have ⟨hIrNoPhiF, hRes⟩ := hBool _ _ _ hRes
    have ⟨hEntNoPhiF, hRes⟩ := hBool _ _ _ hRes
    have ⟨_, hRes⟩ := hBool _ _ _ hRes
    have ⟨_, hRes⟩ := hBool _ _ _ hRes
    have ⟨_, hRes⟩ := hBool _ _ _ hRes
    have ⟨hParamsWfF, hRes⟩ := hBool _ _ _ hRes
    have ⟨_, hRes⟩ := hBool _ _ _ hRes
    have ⟨hFreshF, hRes⟩ := hBool _ _ _ hRes
    have ⟨_, hRes⟩ := hBool _ _ _ hRes
    have ⟨hAvInvF, hRes⟩ := hBool _ _ _ hRes
    have hIsVs : air.isVs = expIr.isVs := (bne_eq_false_iff_eq.mp hStageF).symm
    have hOutCntEq : air.outFieldCount = expIr.outFieldCount := (bne_eq_false_iff_eq.mp hOutCntF).symm
    have hBangTrue : ∀ {b : Bool}, (!b) = false → b = true := by intro b h; cases b <;> first | rfl | cases h
    have hTypeWf : checkIrTypeWf expIr = true := hBangTrue hTyWfF
    have hLaneWf : checkIrLaneWf expIr = true := hBangTrue hLnWfF
    have hNoNonRetOut : checkNoNonRetStoreOutput expIr = true := hBangTrue hNoOutF
    have hIrNoPhi : checkIrBlockBodiesNoPhi expIr = true := hBangTrue hIrNoPhiF
    have hEntNoPhi : checkEntryNoPhi expIr = true := hBangTrue hEntNoPhiF
    have hParamsWf : checkAirParamsWf expIr air = true := hBangTrue hParamsWfF
    have hAirFresh : checkAirIdsFresh air w = true := hBangTrue hFreshF
    have hAvailInv : checkAvailInvariant expIr w (computeAvailIn expIr w) = true := hBangTrue hAvInvF
    have hAvail0 : ((computeAvailIn expIr w).getD 0 []).isEmpty = true := by
      unfold checkAvailInvariant at hAvailInv
      exact (Bool.and_eq_true _ _ |>.mp hAvailInv).1
    let avail := computeAvailIn expIr w
    let vlk := computeVlk expIr
    have hBlocksOk : ∀ b, b < expIr.blocks.size →
        checkBlockEquivWithReason mm expIr air w avail vlk b = .ok () := by
      intro b hb
      have hLoop : ∀ k, k ≤ b →
          validateExpIrToAirLoop mm expIr air w avail vlk k = .ok () →
          checkBlockEquivWithReason mm expIr air w avail vlk b = .ok () := by
        intro k
        induction hdiff : b - k generalizing k with
        | zero =>
          intro _ hL'
          have hk : k = b := by omega
          rw [hk] at hL'
          unfold validateExpIrToAirLoop at hL'
          have hnot : ¬(b ≥ expIr.blocks.size) := by omega
          simp only [hnot, ↓reduceIte] at hL'
          cases hc : checkBlockEquivWithReason mm expIr air w avail vlk b with
          | ok _ => rfl
          | error _ => simp [hc] at hL'
        | succ _ ih =>
          intro _ hL'
          unfold validateExpIrToAirLoop at hL'
          have hnot : ¬(k ≥ expIr.blocks.size) := by omega
          simp only [hnot, ↓reduceIte] at hL'
          cases hc : checkBlockEquivWithReason mm expIr air w avail vlk k with
          | error _ => simp [hc] at hL'
          | ok _ => simp only [hc] at hL'; exact ih (k + 1) (by omega) (by omega) hL'
      exact hLoop 0 (Nat.zero_le b) hRes
    have hAirFreshAt : ∀ eb (insts : List AirInst), air.blocks[eb]? = some insts →
        ∀ ai ∈ insts, ∀ rid, ai.result = some rid →
          rid ≥ airParamEnd air ∧ (eb ≠ 0 → rid ∉ auxIdList w) := by
      intro eb insts hEb ai hAi rid hRid
      unfold checkAirIdsFresh at hAirFresh
      have h1 := List.all_eq_true.mp hAirFresh eb (List.mem_range.mpr (getElem?_lt_size hEb))
      simp only [hEb] at h1
      have h2 := List.all_eq_true.mp h1 ai hAi
      simp only [hRid, Bool.and_eq_true, decide_eq_true_eq] at h2
      refine ⟨h2.1, fun hne hm => ?_⟩
      have hBef : (eb == 0) = false := beq_false_of_ne hne
      have h3 := h2.2; simp only [hBef, Bool.false_eq_true, ↓reduceIte, Bool.not_eq_true'] at h3
      rw [List.contains_iff_mem.mpr hm] at h3; cases h3
    have hInTy : ∀ iid t, airInScalarOf air.isVs air.params iid = some t →
        ∃ info, expIr.toCfg.inputs[iid]? = some info ∧ t = irInputInfoScalar expIr.toCfg.isVs info := by
      intro iid t ht
      unfold airInScalarOf at ht
      split at ht
      · rename_i id kt lanes dt hf
        have hP := Array.find?_some hf
        have hMem := Array.mem_toList_iff.mpr (Array.mem_of_find?_eq_some hf)
        dsimp only at hP
        rw [beq_iff_eq] at hP; subst id
        injection ht with ht
        unfold checkAirParamsWf at hParamsWf
        have hW := List.all_eq_true.mp hParamsWf _ hMem
        dsimp only at hW
        cases hInfo : expIr.inputs[iid]? with
        | none => rw [hInfo] at hW; cases hW
        | some info =>
          rw [hInfo] at hW; dsimp only at hW
          exact ⟨info, hInfo, by
            rw [← ht]
            dsimp only [IrModule.toCfg]
            cases h1 : airInputRoleScalar air.isVs kt dt <;>
              cases h2 : irInputInfoScalar expIr.isVs info <;>
              rw [h1, h2] at hW <;> first | rfl | cases hW⟩
      · cases ht
    intro fuel
    induction fuel with
    | zero => intro _ _ _ _ _ _ _ _ _ h; cases h
    | succ k ih =>
      intro prevIrBb irBb prevEmitBb emitBb irSt airSt obs hSim hPred hRun
      unfold evalIrFrom at hRun
      cases hBb : expIr.blocks[irBb]? with
      | none => simp [hBb] at hRun
      | some bb =>
        have hBlkOk := hBlocksOk irBb (getElem?_lt_size hBb)
        unfold checkBlockEquivWithReason at hBlkOk
        rw [hSim.mapped, hBb] at hBlkOk
        cases hAirBb : air.blocks[emitBb]? with
        | none => simp [hAirBb] at hBlkOk
        | some airInsts =>
          simp only [hAirBb] at hBlkOk
          have ⟨_, hBlkOk⟩ := hBool _ _ _ hBlkOk
          have ⟨_, hBlkOk⟩ := hBool _ _ _ hBlkOk
          cases hIrSplit : splitIrPhis expIr bb.insts with
          | mk irPhis irBody =>
            cases hAirSplit : splitAirPhis airInsts with
            | mk airPhis airBody =>
              simp only [hIrSplit, hAirSplit] at hBlkOk
              have ⟨hPhiF, hBlkOk⟩ := hBool _ _ _ hBlkOk
              have ⟨hNoClF, hBlkOk⟩ := hBool _ _ _ hBlkOk
              let aIn := avail.getD irBb []
              let aAfterPhi := dedupAdd aIn (defsOfList expIr irPhis)
              let inTy := airInScalarOf air.isVs air.params
              let varTy := fun (id : Nat) => (expIr.insts[id]?.map (·.ty)).map ValueType.scalar
              let irSeed := buildIrSeed expIr air w aAfterPhi
              let airSeed := buildAirSeed mm expIr air w (irBb == 0) aAfterPhi
              let symIr := symExecIrBlock mm expIr irSeed irBody
              let symAir := symExecAirBlock mm expIr.isVs (irBb == 0) expIr.maxConstIdx vlk inTy varTy airSeed airBody
              have ⟨hIrOkF, hBlkOk⟩ := hBool _ _ _ hBlkOk
              have ⟨hAirOkF, hBlkOk⟩ := hBool _ _ _ hBlkOk
              have ⟨hVlkF, hBlkOk⟩ := hBool _ _ _ hBlkOk
              have ⟨hDiscF, hBlkOk⟩ := hBool _ _ _ hBlkOk
              have ⟨hScF, hBlkOk⟩ := hBool _ _ _ hBlkOk
              have ⟨hEntAuxF, hBlkOk⟩ := hBool _ _ _ hBlkOk
              have hPhiOk : checkBlockPhis expIr w irBb irPhis airPhis = true := hBangTrue hPhiF
              have hNoClob : checkAirNoClobber air w aIn airInsts = true := hBangTrue hNoClF
              have hSymIrOk : symIr.ok = true := hBangTrue hIrOkF
              have hSymAirOk : symAir.ok = true := hBangTrue hAirOkF
              have hVlkChk : checkVlkAtBlock expIr vlk irPhis symIr.vals = true := hBangTrue hVlkF
              have hDiscSymEq : symIr.discarded = symAir.discarded := bne_eq_false_iff_eq.mp hDiscF
              have hScSymEq : symIr.scratchLog = symAir.scratchLog := decide_eq_true_eq.mp (hBangTrue hScF)
              have hVlkPhi := List.all_eq_true.mp (Bool.and_eq_true _ _ |>.mp hVlkChk).1
              have hVlkVals := List.all_eq_true.mp (Bool.and_eq_true _ _ |>.mp hVlkChk).2
              have hAvBlk : checkAvailAtBlock expIr w avail irBb = true := by
                unfold checkAvailInvariant at hAvailInv
                have h := List.all_eq_true.mp (Bool.and_eq_true _ _ |>.mp hAvailInv).2 irBb
                  (List.mem_range.mpr (getElem?_lt_size hBb))
                simp only [hSim.mapped, Option.isSome_some, ↓reduceIte] at h; exact h
              have hAvParts : (defsOfList expIr irPhis).all (fun r => !aIn.contains r) = true ∧
                  checkBodyReadsAvail expIr irBody aAfterPhi = true ∧
                  (irTermSuccs bb.term).all (fun tgt => (w.irToEmitBb[tgt]?.join).isSome &&
                    listSubsetNat (edgeLiveVals expIr avail irBb tgt) (dedupAdd aAfterPhi (defsOfList expIr irBody))) = true ∧
                  (∀ idx ∈ irPhis, (match expIr.insts[idx]? with
                    | some inst =>
                      if inst.dead then true
                      else match inst.payload with
                        | .phi inc =>
                          (List.range expIr.blocks.size).all fun p =>
                            if !(w.irToEmitBb[p]?.join).isSome then true
                            else match expIr.blocks[p]? with
                              | some pbb =>
                                if !(irTermSuccs pbb.term).contains irBb then true
                                else match inc.find? (fun e => e.1 == p) with
                                  | some (_, v) => (dedupAdd (avail.getD p []) (defsOfList expIr pbb.insts)).contains v &&
                                      (phiIncomingFrom expIr irBb p).contains v
                                  | none => false
                              | none => true
                        | _ => true
                    | none => true) = true) := by
                unfold checkAvailAtBlock at hAvBlk
                simp only [hBb, hIrSplit, Bool.and_eq_true] at hAvBlk
                exact ⟨hAvBlk.1.1.1.1, hAvBlk.1.1.1.2, hAvBlk.1.2, List.all_eq_true.mp hAvBlk.2⟩
              -- Step 1: Phi prefix
              let irStPhi := evalIrBlock O mm expIr env prevIrBb irSt irPhis
              rcases evalIrBlock_phi_step_sound O mm env expIr air w avail vlk prevIrBb prevEmitBb irBb emitBb
                  irSt airSt bb irPhis irBody airInsts airPhis airBody hSim hPred hTypeWf hLaneWf hEntNoPhi
                  hAvail0 hBb hAirBb hIrSplit hAirSplit hPhiOk hNoClob (hAirFreshAt emitBb airInsts hAirBb)
                  hAvParts.1 hAvParts.2.2.2 hVlkPhi with
                ⟨airStPhi, hAirPhiEq, hAirPhiSc, hAirPhiDisc, hIrPhiSc, hIrPhiOut, hIrPhiDisc,
                 hIrPhiEnvTy, hIrPhiDom, hIrPhiLen, hIrPhiClosed, hPhiMatch, hAirPhiValPres, hPhiVlk⟩
              let d0 := irSt.discarded
              let irStPhi0 : IrExecState := { irStPhi with discarded := false }
              let airStPhi0 : AirExecState := { airStPhi with discarded := false }
              have hIrDiscShift : irStPhi = shiftIrDisc d0 irStPhi0 := by
                unfold shiftIrDisc; dsimp only [irStPhi0, d0]; rw [Bool.or_false, ← hIrPhiDisc]
              have hAirDiscShift : airStPhi = shiftAirDisc d0 airStPhi0 := by
                unfold shiftAirDisc; dsimp only [airStPhi0, d0]; rw [Bool.or_false, ← hSim.disc_eq, ← hAirPhiDisc]
              have hBasePhi : ∀ id, id < airParamEnd air → airStPhi.vals id = (initAirState air env).vals id :=
                fun id hlt => by
                  rw [hAirPhiValPres id (fun p hp hEq =>
                    Nat.not_lt_of_ge (hAirFreshAt emitBb airInsts hAirBb p
                      (splitAirPhis_phi_mem airInsts airPhis airBody hAirSplit p hp) id hEq).1 hlt)]
                  exact hSim.base_vals id hlt
              have hAuxAPhi : irBb ≠ 0 → ∀ sid aid, w.scratchAllocaIds[sid]?.join = some aid →
                  airStPhi.vals aid = .ptr (.scratch sid 0 false) := fun hne sid aid h => by
                rw [hAirPhiValPres aid (fun p hp hEq =>
                  (hAirFreshAt emitBb airInsts hAirBb p
                    (splitAirPhis_phi_mem airInsts airPhis airBody hAirSplit p hp) aid hEq).2
                    (fun he => hne (hSim.entry_iff.mpr he)) (aux_mem_list (Or.inl ⟨sid, h⟩)))]
                exact hSim.aux_alloca hne sid aid h
              have hAuxSPhi : irBb ≠ 0 → ∀ s rid, w.rawStreamBaseIds[s]?.join = some rid →
                  airStPhi.vals rid = .vec [.vI32 (evalRawStreamBase expIr.toCfg env s)] := fun hne s rid h => by
                rw [hAirPhiValPres rid (fun p hp hEq =>
                  (hAirFreshAt emitBb airInsts hAirBb p
                    (splitAirPhis_phi_mem airInsts airPhis airBody hAirSplit p hp) rid hEq).2
                    (fun he => hne (hSim.entry_iff.mpr he)) (aux_mem_list (Or.inr (Or.inl ⟨s, h⟩))))]
                exact hSim.aux_stream hne s rid h
              have hAuxFPhi : irBb ≠ 0 → ∀ (s fid : Nat) (sd : IrSamplerInfo), w.fetch4OfsIds[s]?.join = some fid →
                  expIr.samplers[s]? = some sd →
                  airStPhi.vals fid = .vec [
                    .vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texWidth sd.index sd.isDepth))),
                    .vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texHeight sd.index sd.isDepth)))] :=
                fun hne s fid sd h hsd => by
                  rw [hAirPhiValPres fid (fun p hp hEq =>
                    (hAirFreshAt emitBb airInsts hAirBb p
                      (splitAirPhis_phi_mem airInsts airPhis airBody hAirSplit p hp) fid hEq).2
                      (fun he => hne (hSim.entry_iff.mpr he)) (aux_mem_list (Or.inr (Or.inr ⟨s, h⟩))))]
                  exact hSim.aux_fetch4 hne s fid sd h hsd
              -- Step 2: Seeds match + symbolic execution soundness
              have ⟨hIrSeedMatch, hAirSeedMatch⟩ := validateBlock_seeds_match O mm env expIr air w
                aAfterPhi irBb irStPhi irStPhi0 airStPhi airStPhi0 hEnv hAirInLen
                ⟨rfl, rfl, rfl⟩ ⟨rfl, rfl⟩ hIrPhiEnvTy hIrPhiDom hIrPhiLen hIrPhiClosed hPhiMatch
                hBasePhi hAuxAPhi hAuxSPhi hAuxFPhi
                (fun sid idx => by rw [hAirPhiSc, hIrPhiSc]; exact hSim.sc_eq sid idx)
                (fun sid idx => by rw [hIrPhiSc]; exact hSim.sc_len sid idx)
                (fun sid idx lane => by rw [hIrPhiSc]; exact hSim.sc_f32 sid idx lane)
                (hIrPhiOut.trans hSim.outs_empty) rfl rfl
              have hIrBlockSim := symExecIrBlock_sound O hL mm env expIr irStPhi0.vals irStPhi0.scratches
                hTypeWf hEnv hInLen prevIrBb irSeed irStPhi0 irBody hIrSeedMatch hSymIrOk
              have hAirBlockSim := symExecAirBlock_sound O hL mm env expIr.toCfg irStPhi0.vals irStPhi0.scratches
                expIr.isVs (irBb == 0) expIr.maxConstIdx vlk inTy varTy hEnv hInTy
                (fun id lane => by
                  dsimp only [varTy]
                  cases hgi : expIr.insts[id]? with
                  | none => trivial
                  | some inst => exact hIrPhiEnvTy id inst hgi lane)
                (by intro sid idx lane; dsimp only [irStPhi0]; rw [hIrPhiSc]; exact hSim.sc_f32 sid idx lane)
                (by intro hE sid idx; dsimp only [irStPhi0]; rw [hIrPhiSc]; exact hSim.sc_zero (beq_iff_eq.mp hE) sid idx)
                hPhiVlk prevEmitBb airSeed airStPhi0 airBody hAirSeedMatch hSymAirOk
              -- Step 3: Split execution & dispatch terminator
              rw [hBb] at hRun; dsimp only at hRun
              rw [splitIrPhis_append expIr bb.insts irPhis irBody hIrSplit O mm env prevIrBb irSt] at hRun
              rw [show evalIrBlock O mm expIr env prevIrBb irSt irPhis = irStPhi from rfl,
                  hIrDiscShift] at hRun
              unfold shiftIrDisc at hRun
              rw [evalIrBlock_discarded_shift O mm expIr env prevIrBb irStPhi0 d0 irBody] at hRun
              unfold evalAirFrom; rw [hAirBb]; dsimp only
              rw [splitAirPhis_append airInsts airPhis airBody hAirSplit O mm air.isVs env prevEmitBb airSt, hAirPhiEq]
              dsimp only
              rw [hAirDiscShift]
              unfold shiftAirDisc
              rw [evalAirBlock_discarded_shift O mm air.isVs env prevEmitBb airStPhi0 d0 airBody]
              rcases hIrBlockSim with ⟨_, _, hIrValsEq, hIrScEq, hIrScLen, hIrScF32, hIrTyEnd, hIrDomEnd, _, hIrOutsEq, hIrDiscEnd⟩
              rcases hAirBlockSim with ⟨_, _, _, hTermBody⟩
              have hEvalAirIsVs : evalAirBlock O mm expIr.isVs env prevEmitBb airStPhi0 airBody =
                  evalAirBlock O mm air.isVs env prevEmitBb airStPhi0 airBody := by rw [hIsVs]
              rw [hEvalAirIsVs] at hTermBody
              have hBodyNoPhi : ∀ idx ∈ irBody, !isLivePhiIr expIr idx = true := by
                unfold checkIrBlockBodiesNoPhi at hIrNoPhi
                have h := List.all_eq_true.mp hIrNoPhi bb (Array.mem_toList_iff.mpr (Array.mem_of_getElem? hBb))
                simp only [hIrSplit] at h; exact List.all_eq_true.mp h
              have hBodyLen :=
                evalIrBlock_body_len O mm expIr env hEnv hInLen hTypeWf hLaneWf prevIrBb irBody irStPhi0 aAfterPhi
                  hBodyNoPhi hAvParts.2.1 hIrPhiLen
                  (fun sid i => by dsimp only [irStPhi0]; rw [hIrPhiSc]; exact hSim.sc_len sid i)
              have hIrValsPres : ∀ id, (∀ p ∈ symIr.vals, p.1 ≠ id) →
                  (evalIrBlock O mm expIr env prevIrBb irStPhi0 irBody).vals id = irStPhi0.vals id := by
                intro id hNot
                have hNone : symIrLookup symIr.vals id = none := by
                  unfold symIrLookup
                  cases hf : symIr.vals.find? (fun e => e.1 == id) with
                  | none => rfl
                  | some q => exact absurd (by simpa using List.find?_some hf : q.1 = id) (hNot q (List.mem_of_find?_eq_some hf))
                exact (evalIrBlock_vals_unchanged_of_sym_none O mm expIr env prevIrBb
                  irBody (initSymIrState irSeed) irStPhi0 id hBodyNoPhi hSymIrOk hNone).2
              have hVlkVals' : ∀ p ∈ symIr.vals, ∀ lane < irLanes expIr p.1,
                  vlkCovers (certInterval vlk (p.2.getD lane sUndef)) (vlk p.1 lane) = true := by
                intro p hp lane hl
                exact List.all_eq_true.mp (hVlkVals p hp) lane (List.mem_range.mpr hl)
              have hNoOutBody : bb.term ≠ .ret →
                  (evalIrBlock O mm expIr env prevIrBb irStPhi0 irBody).outputs = [] := by
                intro hNR
                unfold checkNoNonRetStoreOutput at hNoNonRetOut
                have h1 := List.all_eq_true.mp hNoNonRetOut bb (Array.mem_toList_iff.mpr (Array.mem_of_getElem? hBb))
                cases ht : bb.term with
                | ret => exact absurd ht hNR
                | br _ | condBr _ _ _ =>
                  rw [ht] at h1; dsimp only at h1
                  exact (evalIrBlock_non_ret_no_out O mm expIr env prevIrBb irBody irStPhi0
                    (fun idx hidx => by
                      have hx := List.all_eq_true.mp h1 idx (splitIrPhis_body_mem expIr bb.insts irPhis irBody hIrSplit idx hidx)
                      cases hgi : expIr.insts[idx]? with
                      | none => rfl
                      | some inst =>
                        rw [hgi] at hx; dsimp only at hx ⊢
                        cases hd : inst.dead with
                        | true => rfl
                        | false =>
                          rw [hd] at hx
                          cases hp : inst.payload <;> rw [hp] at hx <;> exact hx)).trans
                    (hIrPhiOut.trans hSim.outs_empty)
              have hEntAux' : irBb = 0 → checkEntryAux mm expIr w symAir.vals = true := fun h0 => by
                subst h0; exact hBangTrue hEntAuxF
              cases hTerm : bb.term with
              | ret =>
                rw [hTerm] at hBlkOk hRun; dsimp only at hBlkOk hRun
                cases hAT : symAir.term with
                | ret fields =>
                  rw [hAT] at hBlkOk hTermBody; dsimp only at hBlkOk hTermBody
                  have hRetOk : checkExpectedRet expIr symIr.outputs fields = true := by
                    cases hc : checkExpectedRet expIr symIr.outputs fields
                    · rw [hc] at hBlkOk; cases hBlkOk
                    · rfl
                  rcases hTermBody with ⟨airEnd, hAEq, _, _, _, hADisc⟩
                  rw [hAEq]; dsimp only
                  injection hRun with hObs; subst hObs
                  have hH : (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches symAir.scratchLog).2 =
                      (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches symIr.scratchLog).2 := by
                    rw [hScSymEq]
                  dsimp only [symAir] at hH; rw [hH]
                  exact congrArg EvalResult.done (validateBlock_ret_step O mm env expIr air hOutCntEq
                    irStPhi0.vals _ symIr.outputs _ fields d0
                    (evalIrBlock O mm expIr env prevIrBb irStPhi0 irBody).discarded airEnd.discarded hIrOutsEq
                    (by rw [← hIrDiscEnd, hDiscSymEq, ← hADisc]) hRetOk).symm
                | _ => rw [hAT] at hBlkOk; cases hBlkOk
              | br tgt =>
                rw [hTerm] at hBlkOk hRun; dsimp only at hBlkOk hRun
                cases hAT : symAir.term with
                | br tgtEmit =>
                  rw [hAT] at hBlkOk hTermBody; dsimp only at hBlkOk hTermBody
                  have ⟨hTgtsF, hBlkOk⟩ := hBool _ _ _ hBlkOk
                  simp only [Bool.or_eq_false_iff, beq_eq_false_iff_ne, bne_eq_false_iff_eq] at hTgtsF
                  have hTgtLive : ∀ id ∈ edgeLiveVals expIr avail irBb tgt,
                      checkLiveOutVal expIr air w symIr.vals symAir.vals id = true := by
                    split at hBlkOk
                    · rename_i hAll; exact List.all_eq_true.mp hAll
                    · cases hBlkOk
                  rcases hTermBody with ⟨airEnd, hAEq, hAirValsEq, hAirScEq, _, hADisc⟩
                  rw [hAEq]; dsimp only
                  have hSucc := List.all_eq_true.mp hAvParts.2.2.1 tgt (by simp [hTerm, irTermSuccs])
                  have hTgtSim := validateBlock_branch_step O hL mm env expIr air w avail vlk
                    irBb emitBb prevIrBb prevEmitBb tgt tgtEmit irStPhi0 _ airSt airStPhi0 airEnd
                    airInsts airPhis airBody irBody aAfterPhi symIr symAir d0 hEnv hSim hAirBb hAirSplit
                    (hAirFreshAt emitBb airInsts hAirBb) hAirPhiValPres hAEq hTgtsF.1.1 hTgtsF.1.2 hTgtsF.2
                    (Bool.and_eq_true _ _ |>.mp hSucc).2 hBodyLen.1 hIrValsEq hAirValsEq hIrScEq hAirScEq
                    hScSymEq hIrScLen hIrScF32 hIrTyEnd hIrDomEnd (hNoOutBody (by simp [hTerm]))
                    hIrDiscEnd hADisc hDiscSymEq hEntAux' hPhiVlk (computeVlk_oob expIr) hVlkVals' hIrValsPres hTgtLive
                  exact ih irBb tgt emitBb tgtEmit _ _ obs hTgtSim
                    (fun _ => ⟨bb, hBb, hSim.mapped, by simp [hTerm, irTermSuccs]⟩) hRun
                | _ => rw [hAT] at hBlkOk; cases hBlkOk
              | condBr cId tBb eBb =>
                rw [hTerm] at hBlkOk hRun; dsimp only at hBlkOk hRun
                cases hAT : symAir.term with
                | condBr condS tEmit eEmit =>
                  rw [hAT] at hBlkOk hTermBody; dsimp only at hBlkOk hTermBody
                  have ⟨hTgtsF, hBlkOk⟩ := hBool _ _ _ hBlkOk
                  have ⟨hCondF, hBlkOk⟩ := hBool _ _ _ hBlkOk
                  have hCondEq : symIrLookup symIr.vals cId = some [condS] := decide_eq_true_eq.mp (hBangTrue hCondF)
                  simp only [Bool.or_eq_false_iff, beq_eq_false_iff_ne, bne_eq_false_iff_eq] at hTgtsF
                  have hBothLive : ((edgeLiveVals expIr avail irBb tBb).all (checkLiveOutVal expIr air w symIr.vals symAir.vals) &&
                      (edgeLiveVals expIr avail irBb eBb).all (checkLiveOutVal expIr air w symIr.vals symAir.vals)) = true := by
                    split at hBlkOk
                    · assumption
                    · cases hBlkOk
                  have hTLive := List.all_eq_true.mp (Bool.and_eq_true _ _ |>.mp hBothLive).1
                  have hELive := List.all_eq_true.mp (Bool.and_eq_true _ _ |>.mp hBothLive).2
                  rcases hTermBody with ⟨airEnd, hAEq, hAirValsEq, hAirScEq, _, hADisc⟩
                  rw [hAEq]; dsimp only
                  let histEnd := (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches symIr.scratchLog).2
                  have hHistEq : (evalScratchHistory O mm env irStPhi0.vals irStPhi0.scratches symAir.scratchLog).2 = histEnd := by
                    dsimp only [histEnd]; rw [← hScSymEq]
                  have hCondEval : scalarBool ((evalIrBlock O mm expIr env prevIrBb irStPhi0 irBody).vals cId) 0 =
                      match evalSymS O mm env irStPhi0.vals histEnd condS with | .vBool true => true | _ => false := by
                    have h1 := hIrValsEq cId [condS] hCondEq
                    rw [← h1]; simp only [evalSymV, List.map_cons, List.map_nil, scalarBool, List.getElem?_cons_zero]
                    cases evalSymS O mm env irStPhi0.vals histEnd condS with
                    | vBool bv => cases bv <;> rfl
                    | _ => rfl
                  dsimp only [symAir] at hHistEq
                  rw [hHistEq] at hAEq ⊢
                  have hCondT : scalarBool ((evalIrBlock O mm expIr env prevIrBb irStPhi0 irBody).vals cId) 0 = true →
                      evalSymS O mm env irStPhi0.vals histEnd condS = .vBool true := by
                    intro h; rw [hCondEval] at h
                    cases hs : evalSymS O mm env irStPhi0.vals histEnd condS with
                    | vBool bv => cases bv <;> simp [hs] at h; rfl
                    | _ => simp [hs] at h
                  have hCondF : scalarBool ((evalIrBlock O mm expIr env prevIrBb irStPhi0 irBody).vals cId) 0 = false →
                      evalSymS O mm env irStPhi0.vals histEnd condS ≠ .vBool true := by
                    intro h heq; rw [hCondEval, heq] at h; cases h
                  cases hBr : scalarBool ((evalIrBlock O mm expIr env prevIrBb irStPhi0 irBody).vals cId) 0
                  · have hne := hCondF hBr
                    have hM : (match evalSymS O mm env irStPhi0.vals histEnd condS with
                        | .vBool true => tEmit | _ => eEmit) = eEmit := by
                      cases hs : evalSymS O mm env irStPhi0.vals histEnd condS with
                      | vBool bv => cases bv; rfl; exact absurd hs hne
                      | _ => rfl
                    have hAEqE : evalAirBlock O mm air.isVs env prevEmitBb airStPhi0 airBody = .jumped airEnd eEmit := by
                      rw [hAEq]; exact congrArg (AirTermResult.jumped airEnd) hM
                    change evalAirFrom O mm air env k
                      (match evalSymS O mm env irStPhi0.vals histEnd condS with
                        | .vBool true => tEmit | _ => eEmit) emitBb _ = _
                    rw [hM]
                    simp only [hBr, Bool.false_eq_true, ↓reduceIte] at hRun
                    have hSucc := List.all_eq_true.mp hAvParts.2.2.1 eBb (by simp [hTerm, irTermSuccs])
                    have hSimE := validateBlock_branch_step O hL mm env expIr air w avail vlk
                      irBb emitBb prevIrBb prevEmitBb eBb eEmit irStPhi0 _ airSt airStPhi0 airEnd
                      airInsts airPhis airBody irBody aAfterPhi symIr symAir d0 hEnv hSim hAirBb hAirSplit
                      (hAirFreshAt emitBb airInsts hAirBb) hAirPhiValPres hAEqE hTgtsF.1.1.1.1.2 hTgtsF.1.1.2
                      hTgtsF.2 (Bool.and_eq_true _ _ |>.mp hSucc).2 hBodyLen.1 hIrValsEq hAirValsEq hIrScEq
                      hAirScEq hScSymEq hIrScLen hIrScF32 hIrTyEnd hIrDomEnd (hNoOutBody (by simp [hTerm]))
                      hIrDiscEnd hADisc hDiscSymEq hEntAux' hPhiVlk (computeVlk_oob expIr) hVlkVals' hIrValsPres hELive
                    exact ih irBb eBb emitBb eEmit _ _ obs hSimE
                      (fun _ => ⟨bb, hBb, hSim.mapped, by simp [hTerm, irTermSuccs]⟩) hRun
                  · have hT := hCondT hBr
                    rw [hT] at hAEq ⊢; dsimp only at hAEq ⊢
                    simp only [hBr, ↓reduceIte] at hRun
                    have hSucc := List.all_eq_true.mp hAvParts.2.2.1 tBb (by simp [hTerm, irTermSuccs])
                    have hSimT := validateBlock_branch_step O hL mm env expIr air w avail vlk
                      irBb emitBb prevIrBb prevEmitBb tBb tEmit irStPhi0 _ airSt airStPhi0 airEnd
                      airInsts airPhis airBody irBody aAfterPhi symIr symAir d0 hEnv hSim hAirBb hAirSplit
                      (hAirFreshAt emitBb airInsts hAirBb) hAirPhiValPres hAEq hTgtsF.1.1.1.1.1 hTgtsF.1.1.1.2
                      hTgtsF.1.2 (Bool.and_eq_true _ _ |>.mp hSucc).2 hBodyLen.1 hIrValsEq hAirValsEq hIrScEq
                      hAirScEq hScSymEq hIrScLen hIrScF32 hIrTyEnd hIrDomEnd (hNoOutBody (by simp [hTerm]))
                      hIrDiscEnd hADisc hDiscSymEq hEntAux' hPhiVlk (computeVlk_oob expIr) hVlkVals' hIrValsPres hTLive
                    exact ih irBb tBb emitBb tEmit _ _ obs hSimT
                      (fun _ => ⟨bb, hBb, hSim.mapped, by simp [hTerm, irTermSuccs]⟩) hRun
                | _ => rw [hAT] at hBlkOk; cases hBlkOk

theorem validateExpIrToAir_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (expIr : IrModule) (air : AirModule) (w : TranslationWitness)
    (hEnv : envWellTyped O expIr.toCfg env)
    (hInLen : ∀ iid info, expIr.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes)
    (hAirInLen : ∀ iid kt lanes dt, AirParamRole.input iid kt lanes dt ∈ air.params.toList →
      (env.inputVal iid).length = lanes)
    (hVal : validateExpIrToAir mm expIr air w = true)
    (fuel : Nat) (obs : FinalObs)
    (hrun : evalIr O mm expIr env fuel = .done obs) :
    evalAir O mm air env fuel = .done obs := by
  have hEnt : w.irToEmitBb[0]?.join = some 0 := by
    unfold validateExpIrToAir at hVal
    cases hRes : validateExpIrToAirWithReason mm expIr air w with
    | error _ => rw [hRes] at hVal; cases hVal
    | ok u =>
      cases u
      unfold validateExpIrToAirWithReason at hRes
      have hBool : ∀ (b : Bool) (e : String) (x : Except String Unit),
          (if b then .error e else x) = .ok () → b = false ∧ x = .ok () := by
        intro b e x h; cases b <;> simp at h; exact ⟨rfl, h⟩
      have ⟨_, hRes⟩ := hBool _ _ _ hRes
      have ⟨_, hRes⟩ := hBool _ _ _ hRes
      have ⟨_, hRes⟩ := hBool _ _ _ hRes
      have ⟨hE, _⟩ := hBool _ _ _ hRes
      exact bne_eq_false_iff_eq.mp hE
  have hSim0 : BlockSimInv O mm env expIr air w (computeAvailIn expIr w) (computeVlk expIr)
      0 0 0 initIrState (initAirState air env) := by
    refine ⟨hEnt, ⟨fun _ => rfl, fun _ => rfl⟩, fun _ _ _ _ => trivial, fun _ _ => rfl,
            fun _ hid => by simp [edgeLiveVals] at hid,
            fun _ hid => by simp [edgeLiveVals] at hid,
            fun _ hid => by simp [edgeLiveVals] at hid,
            fun _ _ => rfl, fun h => absurd rfl h, fun h => absurd rfl h, fun h => absurd rfl h,
            fun _ _ => rfl, fun _ _ => rfl,
            fun _ _ lane => by match lane with | 0 | 1 | 2 | 3 => trivial | _ + 4 => trivial,
            fun _ _ _ => rfl, rfl, rfl,
            fun _ _ => ⟨fun _ => trivial, fun _ => trivial, fun _ => trivial, fun _ => trivial⟩⟩
  exact validateExpIrToAir_step_sound O hL mm env expIr air w hEnv hInLen hAirInLen hVal
    fuel 0 0 0 0 initIrState (initAirState air env) obs hSim0 (fun h => absurd rfl h) hrun

theorem validateIrToAir_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (preIr expIr : IrModule) (air : AirModule) (w : TranslationWitness)
    (hEnv : envWellTyped O expIr.toCfg env)
    (hInLen : ∀ iid info, expIr.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes)
    (hAirInLen : ∀ iid kt lanes dt, AirParamRole.input iid kt lanes dt ∈ air.params.toList →
      (env.inputVal iid).length = lanes)
    (hVal : validateIrToAir mm preIr expIr air w = true)
    (fuel : Nat) (obs : FinalObs)
    (hrun : evalIr O mm preIr env fuel = .done obs) :
    ∃ fuel', evalAir O mm air env fuel' = .done obs := by
  unfold validateIrToAir at hVal
  cases hRes : validateIrToAirWithReason mm preIr expIr air w with
  | error _ => rw [hRes] at hVal; cases hVal
  | ok _ =>
    unfold validateIrToAirWithReason at hRes
    by_cases hWf : (!checkWfAllExpand preIr) = true
    · simp [hWf] at hRes
    simp only [hWf, Bool.false_eq_true, ↓reduceIte] at hRes
    by_cases hPreSmp : (!checkNoPreAbiSampleFields preIr) = true
    · simp [hPreSmp] at hRes
    simp only [hPreSmp, Bool.false_eq_true, ↓reduceIte] at hRes
    by_cases hExp : (!checkExpandDiscards preIr expIr) = true
    · simp [hExp] at hRes
    simp only [hExp, Bool.false_eq_true, ↓reduceIte] at hRes
    have hWfT : checkWfAllExpand preIr = true := by cases h : checkWfAllExpand preIr <;> simp_all
    have hExpT : checkExpandDiscards preIr expIr = true := by cases h : checkExpandDiscards preIr expIr <;> simp_all
    have hValExp : validateExpIrToAir mm expIr air w = true := by unfold validateExpIrToAir; rw [hRes]
    rcases checkExpandDiscards_sound O mm env preIr expIr fuel obs hWfT hExpT hrun with ⟨fuel', hExpRun⟩
    exact ⟨fuel', validateExpIrToAir_sound O hL mm env expIr air w hEnv hInLen hAirInLen hValExp fuel' obs hExpRun⟩

theorem validateIrToAir_obs_unique (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (preIr expIr : IrModule) (air : AirModule) (w : TranslationWitness)
    (hEnv : envWellTyped O expIr.toCfg env)
    (hInLen : ∀ iid info, expIr.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes)
    (hAirInLen : ∀ iid kt lanes dt, AirParamRole.input iid kt lanes dt ∈ air.params.toList →
      (env.inputVal iid).length = lanes)
    (hVal : validateIrToAir mm preIr expIr air w = true)
    (fuelIr fuelAir : Nat) (obsIr obsAir : FinalObs)
    (hIr : evalIr O mm preIr env fuelIr = .done obsIr)
    (hAir : evalAir O mm air env fuelAir = .done obsAir) :
    obsIr = obsAir := by
  rcases validateIrToAir_sound O hL mm env preIr expIr air w hEnv hInLen hAirInLen hVal fuelIr obsIr hIr with ⟨fuel', hAir'⟩
  let f := max fuel' fuelAir
  exact evalAir_deterministic O mm air env f obsIr obsAir
    (evalAir_fuel_mono O mm air env fuel' f obsIr (Nat.le_max_left ..) hAir')
    (evalAir_fuel_mono O mm air env fuelAir f obsAir (Nat.le_max_right ..) hAir)

end Dxmt9AirValidator
