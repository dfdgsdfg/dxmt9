import Dxmt9AirValidator.Validator
import Dxmt9AirValidator.BitcodeVerify

/-!
# Certified AIR Validator — Negative Controls (`F-SHADER-3.1`–`3.4`)

Seven concrete kernel-checked negative controls (zero `native_decide`)
demonstrating that `validateIrToAir` / semantic checks reject every targeted
translation bug class.
-/

namespace Dxmt9AirValidator

private def mkTestIr (insts : Array IrInst) (blocks : Array IrBlock)
    (outCount : Nat := 1) (outputs : Array IrOutputInfo := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }]) : IrModule :=
  { isVs := false, major := 3, minor := 0
    inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 4⟩, kindTag := 4, d3dType := none }]
    outputs := outputs
    samplers := #[], scratchCounts := #[]
    defFloats := [], maxConstIdx := 0, hasRuntimeConstWrites := false
    useDirectBanks := false, useCompactInt := false, isRawBufferPull := false
    vertexDefaultStride := 0, vertexStreamStrides := #[]
    extraVsPosField := none, extraFsColorField := none, outFieldCount := outCount
    blocks := blocks, insts := insts }

private def mkTestWitness (irToEmit : Array (Option Nat)) (valMap : Array (Option Nat))
    (narrowMask : Array Nat) : TranslationWitness :=
  { irToEmitBb := irToEmit, valMap := valMap, narrowMask := narrowMask
    scratchAllocaIds := #[], rawStreamBaseIds := #[], fetch4OfsIds := #[] }

private theorem findFirstCondDiscard_none_of_noCond (m : IrModule)
    (hNo : checkNoCondDiscard m = true) :
    findFirstCondDiscard m = none := by
  cases hf : findFirstCondDiscard m with
  | none => rfl
  | some p =>
    rcases findFirstCondDiscard_sound m p.1 p.2 hf with ⟨_, instIdx, inst, cond, _, _, hInst, hDead, hPay⟩
    unfold checkNoCondDiscard at hNo
    have hMem : inst ∈ m.insts.toList := Array.mem_toList_iff.mpr (Array.mem_of_getElem? hInst)
    have hChk := List.all_eq_true.mp hNo inst hMem
    rw [hDead, hPay] at hChk
    cases hChk

private theorem checkExpandDiscards_self_of_noCond (m : IrModule)
    (hNo : checkNoCondDiscard m = true) :
    checkExpandDiscards m m = true := by
  unfold checkExpandDiscards
  rw [expandAllCondDiscards_id_when_none m (findFirstCondDiscard_none_of_noCond m hNo)]
  exact decide_eq_true rfl

private theorem isOk_ite_err (b : Bool) (e : String) (x : Except String Unit)
    (hx : (match x with | .ok () => true | .error _ => false) = false) :
    (match (if b then .error e else x) with | .ok () => true | .error _ => false) = false := by
  cases b <;> simp [hx]

private theorem validateIrToAir_false_of_block0_err (mm : MathMode) (ir : IrModule)
    (air : AirModule) (w : TranslationWitness)
    (hNo : checkNoCondDiscard ir = true)
    (hSz : 0 < ir.blocks.size)
    (hErr : (match checkBlockEquivWithReason mm ir air w (computeAvailIn ir w) (computeVlk ir) 0 with
      | .ok () => false | .error _ => true) = true) :
    validateIrToAir mm ir ir air w = false := by
  unfold validateIrToAir validateIrToAirWithReason
  rw [checkExpandDiscards_self_of_noCond ir hNo]
  simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte]
  cases checkWfAllExpand ir
  · rfl
  · simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte]
    unfold validateExpIrToAirWithReason
    repeat apply isOk_ite_err
    have hNot : ¬(0 ≥ ir.blocks.size) := by omega
    rw [validateExpIrToAirLoop]
    simp only [hNot, ↓reduceIte]
    cases hc : checkBlockEquivWithReason mm ir air w (computeAvailIn ir w) (computeVlk ir) 0 with
    | error _ => unfold computeVlk at hc; rw [hc]
    | ok u => cases u; rw [hc] at hErr; cases hErr

private theorem isOk_checkBlock_ret_false (mm : MathMode) (ir : IrModule)
    (air : AirModule) (w : TranslationWitness) (bb : IrBlock) (airInsts : List AirInst)
    (hMap0 : w.irToEmitBb[0]?.join = some 0)
    (hBb0 : ir.blocks[0]? = some bb)
    (hAir0 : air.blocks[0]? = some airInsts)
    (hTerm : bb.term = .ret)
    (hRetFalse : ∀ (vlk : Nat → Nat → Nat),
      let (irPhis, irBody) := splitIrPhis ir bb.insts
      let (_, airBody) := splitAirPhis airInsts
      let aAfterPhi := dedupAdd ((computeAvailIn ir w).getD 0 []) (defsOfList ir irPhis)
      let symIr := symExecIrBlock mm ir (buildIrSeed ir air w aAfterPhi) irBody
      let symAir := symExecAirBlock mm ir.isVs true ir.maxConstIdx vlk
        (airInScalarOf air.isVs air.params)
        (fun id => (ir.insts[id]?.map (·.ty)).map ValueType.scalar)
        (buildAirSeed mm ir air w true aAfterPhi) airBody
      (match symAir.term with
       | .ret fields => checkExpectedRet ir symIr.outputs fields
       | _ => false) = false) :
    (match checkBlockEquivWithReason mm ir air w (computeAvailIn ir w) (computeVlk ir) 0 with
      | .ok () => true | .error _ => false) = false := by
  unfold checkBlockEquivWithReason
  rw [hMap0]; dsimp only
  rw [hBb0, hAir0]; dsimp only
  repeat apply isOk_ite_err
  have hr := hRetFalse (computeVlk ir)
  rw [hTerm]
  cases hSP : splitIrPhis ir bb.insts with
  | mk irPhis irBody =>
    cases hAP : splitAirPhis airInsts with
    | mk airPhis airBody =>
      simp only [hSP, hAP] at hr ⊢
      cases hAT : (symExecAirBlock mm ir.isVs true ir.maxConstIdx (computeVlk ir)
        (airInScalarOf air.isVs air.params)
        (fun id => (ir.insts[id]?.map (·.ty)).map ValueType.scalar)
        (buildAirSeed mm ir air w true (dedupAdd ((computeAvailIn ir w).getD 0 []) (defsOfList ir irPhis)))
        airBody).term with
      | ret fields =>
        simp only [hAT] at hr ⊢
        rw [hr]; rfl
      | _ => rfl

private theorem validateIrToAir_false_of_ret_err (mm : MathMode) (ir : IrModule)
    (air : AirModule) (w : TranslationWitness) (bb : IrBlock) (airInsts : List AirInst)
    (hNo : checkNoCondDiscard ir = true)
    (hSz : 0 < ir.blocks.size)
    (hMap0 : w.irToEmitBb[0]?.join = some 0)
    (hBb0 : ir.blocks[0]? = some bb)
    (hAir0 : air.blocks[0]? = some airInsts)
    (hTerm : bb.term = .ret)
    (hRetFalse : ∀ (vlk : Nat → Nat → Nat),
      let (irPhis, irBody) := splitIrPhis ir bb.insts
      let (_, airBody) := splitAirPhis airInsts
      let aAfterPhi := dedupAdd ((computeAvailIn ir w).getD 0 []) (defsOfList ir irPhis)
      let symIr := symExecIrBlock mm ir (buildIrSeed ir air w aAfterPhi) irBody
      let symAir := symExecAirBlock mm ir.isVs true ir.maxConstIdx vlk
        (airInScalarOf air.isVs air.params)
        (fun id => (ir.insts[id]?.map (·.ty)).map ValueType.scalar)
        (buildAirSeed mm ir air w true aAfterPhi) airBody
      (match symAir.term with
       | .ret fields => checkExpectedRet ir symIr.outputs fields
       | _ => false) = false) :
    validateIrToAir mm ir ir air w = false := by
  apply validateIrToAir_false_of_block0_err mm ir air w hNo hSz
  have h := isOk_checkBlock_ret_false mm ir air w bb airInsts hMap0 hBb0 hAir0 hTerm hRetFalse
  cases hc : checkBlockEquivWithReason mm ir air w (computeAvailIn ir w) (computeVlk ir) 0 <;>
    simp [hc] at h ⊢

/-- Control 1: `kFcmpOne` (6) instead of `kFcmpUne` (14) for D3D9 float `ne` is rejected. -/
theorem neg_fcmp_one_for_ne :
    let ir := mkTestIr
      #[{ result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.bool, 4⟩, dead := false, payload := .binaryOp .ne 0 0 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 bitsOneF32 bitsOneF32 bitsOneF32 bitsOneF32 },
        { result := 3, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 bitsZeroF32 bitsZeroF32 bitsZeroF32 bitsZeroF32 },
        { result := 4, ty := ⟨.float32, 4⟩, dead := false, payload := .ternaryOp .select 1 2 3 },
        { result := 5, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 4 }]
      #[{ id := 0, insts := [0, 1, 2, 3, 4, 5], term := .ret }]
      1 #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }]
    let air : AirModule :=
      { isVs := false, numGlobals := 0, numFunctions := 0, globals := #[]
        constants := #[.cUndef 0, .cF32 bitsOneF32, .cF32 bitsZeroF32, .cAgg [1, 1, 1, 1], .cAgg [2, 2, 2, 2]]
        params := #[.input 0 4 4 none]
        outFieldCount := 1
        blocks := #[[
          { result := some 6, op := .cmp2 5 5 6 }, -- wrong: ONE (6) instead of UNE (14)
          { result := some 7, op := .vselect 3 4 6 },
          { result := some 8, op := .insertVal 0 7 0 },
          { result := none, op := .ret 8 }
        ]] }
    let w := mkTestWitness #[some 0] #[some 5, some 6, some 3, some 4, some 7, none] #[0xf, 0xf, 0xf, 0xf, 0xf, 0x1]
    FcmpPred.ofCode? 6 ≠ some .une ∧
    FcmpPred.ofCode? 14 = some .une ∧
    validateIrToAir .strict ir ir air w = false := by
  dsimp only
  refine ⟨by decide, by decide, ?_⟩
  exact validateIrToAir_false_of_ret_err _ _ _ _ _ _ (by decide) (by decide) rfl rfl rfl rfl (fun _ => rfl)

/-- Control 2: Reading wrong lane index from a narrowed sparse vector (`0b1010`) is rejected. -/
theorem neg_wrong_narrow_lane :
    let ir := mkTestIr
      #[{ result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 10 20 30 40 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .extractLane 0 3 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }]
      #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      1 #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
    let air : AirModule :=
      { isVs := false, numGlobals := 0, numFunctions := 0, globals := #[]
        constants := #[.cUndef 0, .cF32 20, .cF32 40, .cAgg [1, 2], .cInt 0 false]
        params := #[]
        outFieldCount := 1
        blocks := #[[
          { result := some 5, op := .extractElt 3 4 }, -- reads lane 0 (=20) instead of compact lane 1 (=40)
          { result := some 6, op := .insertVal 0 5 0 },
          { result := none, op := .ret 6 }
        ]] }
    let w := mkTestWitness #[some 0] #[some 3, some 5, none] #[0b1010, 0x1, 0x1]
    (packLanes 0b1010 [SVal.vF32 10, .vF32 20, .vF32 30, .vF32 40])[compactLaneIndex 0b1010 3]? = some (.vF32 40) ∧
    (packLanes 0b1010 [SVal.vF32 10, .vF32 20, .vF32 30, .vF32 40])[0]? ≠ some (.vF32 40) ∧
    validateIrToAir .strict ir ir air w = false := by
  dsimp only
  refine ⟨by decide, by decide, ?_⟩
  exact validateIrToAir_false_of_ret_err _ _ _ _ _ _ (by decide) (by decide) rfl rfl rfl rfl (fun _ => rfl)

/-- Control 3: Flipping `VSelect` true/false operands is rejected. -/
theorem neg_flipped_vselect :
    let ir := mkTestIr
      #[{ result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsZeroF32 },
        { result := 3, ty := ⟨.float32, 1⟩, dead := false, payload := .ternaryOp .select 0 1 2 },
        { result := 4, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 3 }]
      #[{ id := 0, insts := [0, 1, 2, 3, 4], term := .ret }]
      1 #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
    let air : AirModule :=
      { isVs := false, numGlobals := 0, numFunctions := 0, globals := #[]
        constants := #[.cUndef 0, .cInt 1 true, .cF32 bitsOneF32, .cF32 bitsZeroF32]
        params := #[]
        outFieldCount := 1
        blocks := #[[
          { result := some 4, op := .vselect 3 2 1 }, -- flipped: false/true swapped
          { result := some 5, op := .insertVal 0 4 0 },
          { result := none, op := .ret 5 }
        ]] }
    let w := mkTestWitness #[some 0] #[some 1, some 2, some 3, some 4, none] #[0x1, 0x1, 0x1, 0x1, 0x1]
    validateIrToAir .strict ir ir air w = false :=
  validateIrToAir_false_of_ret_err _ _ _ _ _ _ (by decide) (by decide) rfl rfl rfl rfl (fun _ => rfl)

/-- Control 4: Deleting `air.discard_fragment` from a discard block is rejected. -/
theorem neg_missing_discard :
    let ir := mkTestIr
      #[{ result := 0, ty := ⟨.void, 0⟩, dead := false, payload := .discard none }]
      #[{ id := 0, insts := [0], term := .ret }]
      0 #[]
    let air : AirModule :=
      { isVs := false, numGlobals := 0, numFunctions := 0, globals := #[]
        constants := #[.cUndef 0]
        params := #[]
        outFieldCount := 0
        blocks := #[[
          { result := none, op := .ret 0 } -- missing call "air.discard_fragment"
        ]] }
    let w := mkTestWitness #[some 0] #[none] #[0x1]
    validateIrToAir .strict ir ir air w = false :=
  validateIrToAir_false_of_block0_err _ _ _ _ (by decide) (by decide) (by decide)

private theorem validateIrToAir_false_of_ret_err_computeVlk (mm : MathMode) (ir : IrModule)
    (air : AirModule) (w : TranslationWitness) (bb : IrBlock) (airInsts : List AirInst)
    (hNo : checkNoCondDiscard ir = true)
    (hSz : 0 < ir.blocks.size)
    (hMap0 : w.irToEmitBb[0]?.join = some 0)
    (hBb0 : ir.blocks[0]? = some bb)
    (hAir0 : air.blocks[0]? = some airInsts)
    (hTerm : bb.term = .ret)
    (hRetFalse :
      let (irPhis, irBody) := splitIrPhis ir bb.insts
      let (_, airBody) := splitAirPhis airInsts
      let aAfterPhi := dedupAdd ((computeAvailIn ir w).getD 0 []) (defsOfList ir irPhis)
      let symIr := symExecIrBlock mm ir (buildIrSeed ir air w aAfterPhi) irBody
      let symAir := symExecAirBlock mm ir.isVs true ir.maxConstIdx (computeVlk ir)
        (airInScalarOf air.isVs air.params)
        (fun id => (ir.insts[id]?.map (·.ty)).map ValueType.scalar)
        (buildAirSeed mm ir air w true aAfterPhi) airBody
      (match symAir.term with
       | .ret fields => checkExpectedRet ir symIr.outputs fields
       | _ => false) = false) :
    validateIrToAir mm ir ir air w = false := by
  apply validateIrToAir_false_of_block0_err mm ir air w hNo hSz
  have h : (match checkBlockEquivWithReason mm ir air w (computeAvailIn ir w) (computeVlk ir) 0 with
      | .ok () => true | .error _ => false) = false := by
    unfold checkBlockEquivWithReason
    rw [hMap0]; dsimp only
    rw [hBb0, hAir0]; dsimp only
    repeat apply isOk_ite_err
    rw [hTerm]
    cases hSP : splitIrPhis ir bb.insts with
    | mk irPhis irBody =>
      cases hAP : splitAirPhis airInsts with
      | mk airPhis airBody =>
        simp only [hSP, hAP] at hRetFalse ⊢
        cases hAT : (symExecAirBlock mm ir.isVs true ir.maxConstIdx (computeVlk ir)
          (airInScalarOf air.isVs air.params)
          (fun id => (ir.insts[id]?.map (·.ty)).map ValueType.scalar)
          (buildAirSeed mm ir air w true (dedupAdd ((computeAvailIn ir w).getD 0 []) (defsOfList ir irPhis)))
          airBody).term with
        | ret fields =>
          simp only [hAT] at hRetFalse ⊢
          rw [hRetFalse]; rfl
        | _ => rfl
  cases hc : checkBlockEquivWithReason mm ir air w (computeAvailIn ir w) (computeVlk ir) 0 <;>
    simp [hc] at h ⊢

/-- Control 5: Unguarded fast `fdiv 1.0 / x` for D3D9 `rcp` is rejected. -/
theorem neg_missing_rcp_zero_guard :
    let ir := mkTestIr
      #[{ result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .unaryOp .rcp 0 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }]
      #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      1 #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }]
    let air : AirModule :=
      { isVs := false, numGlobals := 0, numFunctions := 0, globals := #[]
        constants := #[.cUndef 0, .cF32 bitsOneF32, .cAgg [1, 1, 1, 1]]
        params := #[.input 0 4 4 none]
        outFieldCount := 1
        blocks := #[[
          { result := some 4, op := .binop 4 2 3 31 }, -- unguarded fast fdiv
          { result := some 5, op := .insertVal 0 4 0 },
          { result := none, op := .ret 5 }
        ]] }
    let w := mkTestWitness #[some 0] #[some 3, some 4, none] #[0xf, 0xf, 0x1]
    validateIrToAir .fastMath ir ir air w = false :=
  validateIrToAir_false_of_ret_err_computeVlk _ _ _ _ _ _ (by decide) (by decide) rfl rfl rfl rfl rfl

/-- Control 6: Swapping MRT `insertVal` field indices (`0` and `1`) is rejected. -/
theorem neg_swapped_output_field :
    let ir := mkTestIr
      #[{ result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsZeroF32 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 0 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 1 1 }]
      #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      2 #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 },
          { id := 1, ty := ⟨.float32, 1⟩, outFieldIdx := 1 }]
    let air : AirModule :=
      { isVs := false, numGlobals := 0, numFunctions := 0, globals := #[]
        constants := #[.cUndef 0, .cF32 bitsOneF32, .cF32 bitsZeroF32]
        params := #[]
        outFieldCount := 2
        blocks := #[[
          { result := some 3, op := .insertVal 0 1 1 }, -- swapped: field 1 gets 1.0
          { result := some 4, op := .insertVal 3 2 0 }, -- swapped: field 0 gets 0.0
          { result := none, op := .ret 4 }
        ]] }
    let w := mkTestWitness #[some 0] #[some 1, some 2, none, none] #[0x1, 0x1, 0x1, 0x1]
    validateIrToAir .strict ir ir air w = false :=
  validateIrToAir_false_of_ret_err _ _ _ _ _ _ (by decide) (by decide) rfl rfl rfl rfl (fun _ => rfl)

/-- Control 7: Broken `Phi` predecessor mapping after conditional discard expansion is rejected. -/
theorem neg_broken_phi_pred :
    let phiInst : IrInst :=
      { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .phi [(0, 1)] }
    let preIr := mkTestIr
      #[{ result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool false },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .phi [(0, 1)] },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .discard (some 0) }]
      #[{ id := 0, insts := [0, 1, 3], term := .br 1 },
        { id := 1, insts := [2], term := .ret }]
      0 #[]
    let badExpIr := mkTestIr
      #[{ result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool false },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        phiInst, -- dangling pred=0 instead of contBb=3
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .discard none }]
      #[{ id := 0, insts := [0, 1], term := .condBr 0 2 3 },
        { id := 1, insts := [2], term := .ret },
        { id := 2, insts := [3], term := .br 3 },
        { id := 3, insts := [], term := .br 1 }]
      0 #[]
    let air : AirModule :=
      { isVs := false, numGlobals := 0, numFunctions := 0, globals := #[]
        constants := #[.cUndef 0, .cInt 0 true, .cF32 bitsOneF32]
        params := #[]
        outFieldCount := 0
        blocks := #[] }
    let w := mkTestWitness #[some 0, some 1, some 2, some 3] #[some 1, some 2, some 3, none] #[0x1, 0x1, 0x1, 0x1]
    checkExpandDiscards preIr badExpIr = false ∧
    validateIrToAir .strict preIr badExpIr air w = false := by
  dsimp only
  have hExp :
      checkExpandDiscards
        (mkTestIr
          #[{ result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool false },
            { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
            { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .phi [(0, 1)] },
            { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .discard (some 0) }]
          #[{ id := 0, insts := [0, 1, 3], term := .br 1 },
            { id := 1, insts := [2], term := .ret }]
          0 #[])
        (mkTestIr
          #[{ result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool false },
            { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
            { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .phi [(0, 1)] },
            { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .discard none }]
          #[{ id := 0, insts := [0, 1], term := .condBr 0 2 3 },
            { id := 1, insts := [2], term := .ret },
            { id := 2, insts := [3], term := .br 3 },
            { id := 3, insts := [], term := .br 1 }]
          0 #[]) = false := by
    let preIr := mkTestIr
      #[{ result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool false },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .phi [(0, 1)] },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .discard (some 0) }]
      #[{ id := 0, insts := [0, 1, 3], term := .br 1 },
        { id := 1, insts := [2], term := .ret }]
      0 #[]
    let badExpIr := mkTestIr
      #[{ result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool false },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .phi [(0, 1)] },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .discard none }]
      #[{ id := 0, insts := [0, 1], term := .condBr 0 2 3 },
        { id := 1, insts := [2], term := .ret },
        { id := 2, insts := [3], term := .br 3 },
        { id := 3, insts := [], term := .br 1 }]
      0 #[]
    change checkExpandDiscards preIr badExpIr = false
    cases hc : checkExpandDiscards preIr badExpIr with
    | false => rfl
    | true =>
      have hEq : expandAllCondDiscards preIr = badExpIr := checkExpandDiscards_eq hc
      have hCnt : countCondDiscards preIr = 1 := by decide
      cases hf : findFirstCondDiscard preIr with
      | none =>
        rw [expandAllCondDiscards_id_when_none preIr hf] at hEq
        have hNe : preIr ≠ badExpIr := by decide
        exact absurd hEq hNe
      | some p =>
        rcases p with ⟨b, pos⟩
        rcases findFirstCondDiscard_sound preIr b pos hf with ⟨bb, instIdx, inst, cond, hBb, hPos, hInst, _, hPay⟩
        have hb0 : b = 0 ∧ pos = 2 := by
          match b with
          | 0 =>
            simp [preIr, mkTestIr] at hBb
            subst hBb
            match pos with
            | 0 => simp at hPos; subst hPos; simp [preIr, mkTestIr] at hInst; subst hInst; cases hPay
            | 1 => simp at hPos; subst hPos; simp [preIr, mkTestIr] at hInst; subst hInst; cases hPay
            | 2 => exact ⟨rfl, rfl⟩
            | _ + 3 => simp at hPos
          | 1 =>
            simp [preIr, mkTestIr] at hBb
            subst hBb
            match pos with
            | 0 => simp at hPos; subst hPos; simp [preIr, mkTestIr] at hInst; subst hInst; cases hPay
            | _ + 1 => simp at hPos
          | _ + 2 => simp [preIr, mkTestIr] at hBb
        rcases hb0 with ⟨rfl, rfl⟩
        have hNo1 : checkNoCondDiscard (expandOneCondDiscard preIr 0 2) = true := by
          simp [checkNoCondDiscard, expandOneCondDiscard, preIr, mkTestIr, remapPhiPredInInst]
        have hF1 : findFirstCondDiscard (expandOneCondDiscard preIr 0 2) = none :=
          findFirstCondDiscard_none_of_noCond _ hNo1
        unfold expandAllCondDiscards at hEq
        rw [hCnt] at hEq
        unfold expandAllCondDiscardsAux at hEq
        rw [hf] at hEq; dsimp only at hEq
        unfold expandAllCondDiscardsAux at hEq
        rw [hF1] at hEq; dsimp only at hEq
        have hNe1 : expandOneCondDiscard preIr 0 2 ≠ badExpIr := by
          intro h
          have hI := congrArg (fun m => m.insts[2]?) h
          simp [expandOneCondDiscard, preIr, badExpIr, mkTestIr, remapPhiPredInInst] at hI
        exact absurd hEq hNe1
  refine ⟨hExp, ?_⟩
  unfold validateIrToAir validateIrToAirWithReason
  rw [hExp]
  cases checkWfAllExpand _ <;> rfl

/-- Positive control: narrowed `Phi` (`0x1` single lane and `0x5` two lanes) passes `checkBlockPhis`. -/
theorem pos_narrowed_phi_check_ok :
    let mkIr := fun (_ : Unit) =>
      mkTestIr
        #[{ result := 0, ty := ⟨.float32, 4⟩, dead := false,
            payload := .constFloat4 bitsOneF32 bitsZeroF32 bitsOneF32 bitsZeroF32 },
          { result := 1, ty := ⟨.float32, 4⟩, dead := false,
            payload := .constFloat4 bitsZeroF32 bitsOneF32 bitsZeroF32 bitsOneF32 },
          { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .phi [(0, 0), (1, 1)] }]
        #[{ id := 0, insts := [0], term := .br 2 },
          { id := 1, insts := [1], term := .br 2 },
          { id := 2, insts := [2], term := .ret }]
    let airPhis : List AirInst :=
      [{ op := .phi [(10, 0), (11, 1)], result := some 12 }]
    let w1 := mkTestWitness #[some 0, some 1, some 2] #[some 10, some 11, some 12] #[1, 1, 1]
    let w5 := mkTestWitness #[some 0, some 1, some 2] #[some 10, some 11, some 12] #[5, 5, 5]
    checkBlockPhis (mkIr ()) w1 2 [2] airPhis = true ∧
    checkBlockPhis (mkIr ()) w5 2 [2] airPhis = true := by
  decide

/-- Negative control: `Phi` incoming operand with mismatched mask (`0x3` into `0x1` Phi) is rejected. -/
theorem neg_narrowed_phi_mismatched_incoming_mask :
    let ir := mkTestIr
      #[{ result := 0, ty := ⟨.float32, 4⟩, dead := false,
          payload := .constFloat4 bitsOneF32 bitsZeroF32 bitsZeroF32 bitsZeroF32 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .phi [(0, 0)] }]
      #[{ id := 0, insts := [0], term := .br 1 },
        { id := 1, insts := [1], term := .ret }]
    let w := mkTestWitness #[some 0, some 1] #[some 10, some 11] #[3, 1]
    let airPhis : List AirInst := [{ op := .phi [(10, 0)], result := some 11 }]
    checkBlockPhis ir w 1 [1] airPhis = false := by
  decide

/-- Negative control: `Phi` narrowed to empty mask (`0x0`) is rejected. -/
theorem neg_narrowed_phi_empty_mask :
    let ir := mkTestIr
      #[{ result := 0, ty := ⟨.float32, 4⟩, dead := false,
          payload := .constFloat4 bitsOneF32 bitsZeroF32 bitsZeroF32 bitsZeroF32 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .phi [(0, 0)] }]
      #[{ id := 0, insts := [0], term := .br 1 },
        { id := 1, insts := [1], term := .ret }]
    let w := mkTestWitness #[some 0, some 1] #[some 10, some 11] #[0, 0]
    let airPhis : List AirInst := [{ op := .phi [(10, 0)], result := some 11 }]
    checkBlockPhis ir w 1 [1] airPhis = false := by
  decide

/-- Positive & negative controls: `Pow(x, -0.5)` lowers to `air.fast_rsqrt(air.fabs(x))`
    (omitting `air.fabs` is rejected). -/
theorem pos_and_neg_pow_neg_half_sym :
    let x : SymS := .leaf (.input 0 0)
    let irPow : SymS := symIrBinaryLane .fastMath .pow .float32 x (sF32 bitsNegHalfF32)
    let airGood : SymS := mkRsq (.un .fabs x)
    let airNoAbs : SymS := mkRsq x
    (airGood == irPow) = true ∧ (airNoAbs == irPow) = false := by
  decide

/-- Positive & negative controls: `Pow(x, -1.5)` lowers to `r = air.fast_rsqrt(air.fabs(x)); (r * r) * r`
    (emitting only `r * r` is rejected). -/
theorem pos_and_neg_pow_neg_three_halves_sym :
    let x : SymS := .leaf (.input 0 0)
    let irPow : SymS := symIrBinaryLane .fastMath .pow .float32 x (sF32 bitsNegThreeHalvesF32)
    let r : SymS := mkRsq (.un .fabs x)
    let airGood : SymS := mkFmul .fastMath false (mkFmul .fastMath false r r) r
    let airTrunc : SymS := mkFmul .fastMath false r r
    (airGood == irPow) = true ∧ (airTrunc == irPow) = false := by
  decide

/-- Positive & negative controls: `fmin(air.fast_rsqrt(s), FLT_MAX)` folds to `rsqStrict s`
    when `s` is statically proven non-negative (`dot3(x, x)`), and stays `fmin` on unknown `s`. -/
theorem pos_and_neg_fmin_rsq_nonneg_sym :
    let x0 : SymS := .leaf (.input 0 0)
    let x1 : SymS := .leaf (.input 0 1)
    let x2 : SymS := .leaf (.input 0 2)
    let dpSelf : SymS := .dot3 x0 x1 x2 x0 x1 x2
    let vlk0 : Nat → Nat → Nat := fun _ _ => 0
    let folded := mkFminVlk .fastMath vlk0 (.un .frsq dpSelf) (sF32 bitsFltMaxF32)
    let kept := mkFminVlk .fastMath vlk0 (.un .frsq x0) (sF32 bitsFltMaxF32)
    (folded == .un .rsqStrict dpSelf) = true ∧ (kept == .un .rsqStrict x0) = false := by
  decide

/-- Positive control: `fmin(mkRsqVlk(fabs x), FLT_MAX)` folds `pow(x, -0.5)` back to
    `rsqStrict(fabs x)` matching `rsq(abs(x))` Tier-2 lowering. -/
theorem pos_fmin_rsq_abs_fold :
    let x0 : SymS := .leaf (.input 0 0)
    let vlk0 : Nat → Nat → Nat := fun _ _ => 0
    (mkFminVlk .fastMath vlk0 (mkRsqVlk .fastMath vlk0 (.un .fabs x0)) (sF32 bitsFltMaxF32) ==
      .un .rsqStrict (.un .fabs x0)) = true := by
  decide

/-- Cross-block `vlkAbsGe1e3` (bit 3) certifies `dot3(v, v) >= 1e-6f` across blocks and is
    dropped by non-convex `lrp(0.5, -1, 1)`. -/
theorem pos_and_neg_vlk_abs_ge1e3_cross_block_and_lrp :
    let x0 : SymS := .leaf (.var 1 0)
    let x1 : SymS := .leaf (.var 1 1)
    let x2 : SymS := .leaf (.var 1 2)
    let dp : SymS := .dot3 x0 x1 x2 x0 x1 x2
    let vlkPos : Nat → Nat → Nat := fun id lane => if id == 1 && lane == 2 then mkVlk 0 true true else 0
    let vlkZero : Nat → Nat → Nat := fun _ _ => 0
    let lrpMix : SymS := .tri .lrp (sF32 bitsHalfF32) (sF32 bitsNegOneF32) (sF32 bitsOneF32)
    certLowerBoundGe1e6 vlkPos dp = true ∧
    certLowerBoundGe1e6 vlkZero dp = false ∧
    vlkAbsGe1e3 (certInterval vlkPos lrpMix) = false := by
  decide

private def mkMinimalBcFixture (retArg : Nat) (calleeName : String) (phiPred : Nat)
    (callFlag : Nat := 32768) (fmStr : String := "air.compile.fast_math_enable")
    (fragNode : List Nat := [13, 22, 23]) (vattrs : List DecodedMetallibAttr := []) :
    DecodedMetallib × DecodedBcModule × AirModule :=
  let types : Array DecodedBcType := #[
    { code := 2, ops := [] },            -- 0: void
    { code := 3, ops := [] },            -- 1: float
    { code := 18, ops := [1, 1] },       -- 2: packed { float }
    { code := 21, ops := [0, 2] },       -- 3: { float } ()
    { code := 21, ops := [0, 1, 1] },    -- 4: float (float)
    { code := 7, ops := [32] },          -- 5: i32
    { code := 8, ops := [3, 0] }         -- 6: ptr(fnType 3, 0)
  ]
  let mtlb : DecodedMetallib := {
    functions := [{ name := "fragmentMain", stage := 1, hash := ByteArray.empty, mdSize := 0,
                    vertexAttrs := vattrs }]
    paddedBitcode := ByteArray.empty
    rawBitcode := ByteArray.empty
  }
  let bc : DecodedBcModule := {
    ident := "dxmt9-air-cleanroom"
    identEpoch := some 0
    version := 2
    triple := "air64-apple-macosx14.0.0"
    types := types
    globals := #[]
    functions := #[
      { strOff := 0, strLen := 0, name := "fragmentMain", fnTypeId := 3, isProto := false },
      { strOff := 0, strLen := 0, name := calleeName, fnTypeId := 4, isProto := true }
    ]
    constants := #[
      .cUndef 2, .cFloat 1 0x3f800000,
      .cInt 5 2, .cInt 5 6, .cInt 5 0, .cInt 5 3, .cInt 5 1
    ]
    blocks := #[[
      .phi 9 1 [(8, phiPred)],
      .standard true (some 10) 34 [0, callFlag, 4, 1, 9],
      .standard true (some 11) 27 [2, 10, 0],
      .standard false none 10 [retArg]
    ]]
    metadata := #[
      .val 5 4, .val 5 5, .val 5 6, .node [1, 2, 3],                    -- 0..3: air.version
      .str "Metal", .val 5 7, .val 5 8, .node [5, 6, 7, 3],             -- 4..7: air.language_version
      .str fmStr, .node [9],                                            -- 8..9: fast_math
      .str "air.compile.denorms_disable", .node [11],                   -- 10..11: denorms
      .val 6 0,                                                         -- 12: entry fn ref
      .str "air.depth", .str "air.depth_qualifier", .str "air.any",     -- 13..15
      .str "air.arg_type_name", .str "float",                           -- 16..17
      .str "air.arg_name", .str "depth",                                -- 18..19
      .node [14, 15, 16, 17, 18, 19, 20],                               -- 20: depth outMd
      .node [21], .node [], .node fragNode                              -- 21..23: outMds, inMds, fnMd
    ]
    namedMetadata := [
      ("air.version", [3]),
      ("air.language_version", [7]),
      ("air.compile_options", [9, 11]),
      ("air.fragment", [23])
    ]
    strtab := ByteArray.empty
  }
  let air : AirModule := {
    isVs := false, numGlobals := 0, numFunctions := 2, globals := #[]
    constants := #[
      .cUndef 0, .cF32 0x3f800000,
      .cInt 2 false, .cInt 6 false, .cInt 0 false, .cInt 3 false, .cInt 1 false
    ]
    params := #[]
    outFieldCount := 1
    blocks := #[[
      { result := some 9, op := .phi [(8, 0)] },
      { result := some 10, op := .call "air.fabs" [9] true },
      { result := some 11, op := .insertVal 2 10 0 },
      { result := none, op := .ret 11 }
    ]]
  }
  (mtlb, bc, air)

/-- Positive control: matching decoded bitcode passes `verifyDecodedBitcodeMatchesAir`. -/
theorem pos_bc_minimal_matches :
    let (mtlb, bc, air) := mkMinimalBcFixture 11 "air.fabs" 0
    (verifyDecodedBitcodeMatchesAir mtlb bc air).isOk = true := by
  decide

set_option maxRecDepth 4096 in
/-- FIPS 180-4 SHA-256 test vector: empty string. -/
theorem pos_sha256_empty_fips :
    sha256 ByteArray.empty =
      ByteArray.mk #[
        0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14,
        0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24,
        0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c,
        0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55
      ] := by
  decide

set_option maxRecDepth 4096 in
/-- FIPS 180-4 SHA-256 test vector: `"abc"`. -/
theorem pos_sha256_abc_fips :
    sha256 (ByteArray.mk #[0x61, 0x62, 0x63]) =
      ByteArray.mk #[
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad
      ] := by
  decide

/-- Negative control: truncated 87-byte MTLB buffer rejected by `parseMetallibContainer`. -/
theorem neg_mtlb_truncated_87_bytes :
    (parseMetallibContainer (ByteArray.mk (Array.replicate 87 0))).isOk = false := by
  decide

/-- Negative control: invalid LLVM bitcode magic is rejected by `decodeLlvmBitcode`. -/
theorem neg_bc_bad_magic :
    (decodeLlvmBitcode (ByteArray.mk #[0x42, 0x43, 0xc0, 0xdf])).isOk = false := by
  unfold decodeLlvmBitcode
  rfl

/-- Negative control: swapped STRTAB callee name is rejected by `verifyDecodedBitcodeMatchesAir`. -/
theorem neg_bc_swapped_callee_name :
    let (mtlb, bc, air) := mkMinimalBcFixture 11 "air.fneg" 0
    (verifyDecodedBitcodeMatchesAir mtlb bc air).isOk = false := by
  decide

/-- Negative control: off-by-one RET operand ID is rejected by `verifyDecodedBitcodeMatchesAir`. -/
theorem neg_bc_off_by_one_operand :
    let (mtlb, bc, air) := mkMinimalBcFixture 10 "air.fabs" 0
    (verifyDecodedBitcodeMatchesAir mtlb bc air).isOk = false := by
  decide

/-- Negative control: corrupted PHI predecessor edge is rejected by `verifyDecodedBitcodeMatchesAir`. -/
theorem neg_bc_bad_phi_edge :
    let (mtlb, bc, air) := mkMinimalBcFixture 11 "air.fabs" 1
    (verifyDecodedBitcodeMatchesAir mtlb bc air).isOk = false := by
  decide

/-- Negative control: CALL missing explicit-type flag `1 << 15` is rejected. -/
theorem neg_bc_bad_call_explicit_flag :
    let (mtlb, bc, air) := mkMinimalBcFixture 11 "air.fabs" 0 (callFlag := 0)
    (verifyDecodedBitcodeMatchesAir mtlb bc air).isOk = false := by
  decide

/-- Negative control: `!air.fragment` omitting `outMds` and `inMds` is rejected. -/
theorem neg_bc_corrupt_in_mds :
    let (mtlb, bc, air) := mkMinimalBcFixture 11 "air.fabs" 0 (fragNode := [13])
    (verifyDecodedBitcodeMatchesAir mtlb bc air).isOk = false := by
  decide

/-- Negative control: `fast_math_enable` under `MathMode.strict` is rejected. -/
theorem neg_bc_bad_fast_math_compile_option :
    let (mtlb, bc, air) := mkMinimalBcFixture 11 "air.fabs" 0
    (verifyDecodedBitcodeMatchesAirEx mtlb bc (some .strict) none air).isOk = false := by
  decide

/-- Negative control: unexpected/inactive `VATT` entry on a fragment shader is rejected. -/
theorem neg_bc_bad_vatt_inactive :
    let (mtlb, bc, air) := mkMinimalBcFixture 11 "air.fabs" 0
      (vattrs := [{ name := "in0", location := 0, active := false, typeCode := 6 }])
    (verifyDecodedBitcodeMatchesAir mtlb bc air).isOk = false := by
  decide

/-- Negative control: ALLOCA with corrupted align (5 instead of 69) is rejected. -/
theorem neg_bc_bad_alloca_align :
    let (mtlb, bc0, air0) := mkMinimalBcFixture 11 "air.fabs" 0
    let types' := bc0.types ++ #[
      { code := 12, ops := [4, 1] },  -- 7: <4 x float>
      { code := 11, ops := [1, 7] }   -- 8: [1 x <4 x float>]
    ]
    let bc : DecodedBcModule := {
      bc0 with
      types := types'
      blocks := #[[
        .standard true (some 9) 19 [8, 5, 8, 5], -- align=5 (bad; must be 69)
        .standard false none 10 [11]
      ]]
    }
    let air : AirModule := {
      air0 with
      blocks := #[[
        { result := some 9, op := .alloca 0 1 },
        { result := none, op := .ret 11 }
      ]]
    }
    (verifyDecodedBitcodeMatchesAir mtlb bc air).isOk = false := by
  decide

/-- Negative control: GEP5 with nonzero `idx0` (cInt 1 instead of cInt 0) is rejected. -/
theorem neg_bc_bad_gep5_nonzero_idx0 :
    let (mtlb, bc0, air0) := mkMinimalBcFixture 11 "air.fabs" 0
    let types' := bc0.types ++ #[
      { code := 12, ops := [4, 1] },  -- 7: <4 x float>
      { code := 11, ops := [1, 7] }   -- 8: [1 x <4 x float>]
    ]
    let bc : DecodedBcModule := {
      bc0 with
      types := types'
      blocks := #[[
        .standard true (some 9) 43 [1, 8, 0, 8, 6], -- idx0=8 (i32 1, bad; must be 0)
        .standard false none 10 [11]
      ]]
    }
    let air : AirModule := {
      air0 with
      blocks := #[[
        { result := some 9, op := .gep 0 6 false true },
        { result := none, op := .ret 11 }
      ]]
    }
    (verifyDecodedBitcodeMatchesAir mtlb bc air).isOk = false := by
  decide

/-- F31: AIR validator rejects IR carrying pre-ABI `allowPs1StageProjection` or `ps1BumpDelta`. -/
theorem neg_air_rejects_pre_abi_sample_fields :
    let m : IrModule := {
      isVs := false, major := 1, minor := 1,
      inputs := #[], outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }],
      samplers := #[{ index := 0, texType := .twoD, isDepth := false, isShadow := false,
                      isHalf := false, fusedTileSlot := none }],
      scratchCounts := #[], defFloats := [],
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }],
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false,
          payload := .sampleTex 0 .plain 0 none none none false false true none },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ],
      extraVsPosField := none, extraFsColorField := none, outFieldCount := 1,
      maxConstIdx := 0, hasRuntimeConstWrites := false, useDirectBanks := false,
      useCompactInt := false, isRawBufferPull := false,
      vertexDefaultStride := 0, vertexStreamStrides := #[]
    }
    checkNoPreAbiSampleFields m = false := by
  decide

private def mkGuardedRcpFixture (fmf : Nat) : IrModule × AirModule × TranslationWitness :=
  let ir0 := mkTestIr
    #[{ result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
      { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .rcp 0 },
      { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }]
    #[{ id := 0, insts := [0, 1, 2], term := .ret }]
    1 #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
  let ir := { ir0 with inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 4, d3dType := none }] }
  -- constants: 0=undefOut, 1=0.0, 2=1.0, 3=FLT_MAX, 4=-FLT_MAX
  -- param: 5=in0 (scalar f32)
  let air : AirModule :=
    { isVs := false, numGlobals := 0, numFunctions := 0, globals := #[]
      constants := #[.cUndef 0, .cF32 bitsZeroF32, .cF32 bitsOneF32,
                     .cF32 bitsFltMaxF32, .cF32 bitsNegFltMaxF32]
      params := #[.input 0 4 1 none]
      outFieldCount := 1
      blocks := #[[
        { result := some 6, op := .binop 4 2 5 fmf },
        { result := some 7, op := .cmp2 6 3 2 },   -- ogt FLT_MAX
        { result := some 8, op := .vselect 3 6 7 },
        { result := some 9, op := .cmp2 8 4 4 },   -- olt -FLT_MAX
        { result := some 10, op := .vselect 4 8 9 },
        { result := some 11, op := .cmp2 5 1 1 },  -- oeq 0.0
        { result := some 12, op := .vselect 3 10 11 },
        { result := some 13, op := .insertVal 0 12 0 },
        { result := none, op := .ret 13 }
      ]] }
  let w := mkTestWitness #[some 0] #[some 5, some 12, none] #[0x1, 0x1, 0x1]
  (ir, air, w)

/-- Phase 3 control: guarded `fdiv` with `arcp` only (`fmf = 16`) under `fastMath` folds to `rcpStrict` and is accepted. -/
theorem pos_guarded_rcp_with_arcp_accepted :
    let (ir, air, w) := mkGuardedRcpFixture 16
    (match checkBlockEquivWithReason .fastMath ir air w (computeAvailIn ir w) (fun _ _ => 0) 0 with
     | .ok () => true | .error _ => false) = true := rfl

/-- Phase 3 control: guarded `fdiv` with `nnan|ninf` (`fmf = 31`) under `fastMath` is rejected. -/
theorem neg_guarded_rcp_with_ninf_rejected :
    let (ir, air, w) := mkGuardedRcpFixture 31
    validateIrToAir .fastMath ir ir air w = false :=
  validateIrToAir_false_of_ret_err_computeVlk _ _ _ _ _ _ (by decide) (by decide) rfl rfl rfl rfl rfl

/-- Phase 3 control: guarded `fdiv` with `arcp` (`fmf = 16`) under `strict` mode is rejected. -/
theorem neg_guarded_rcp_arcp_strict_rejected :
    let (ir, air, w) := mkGuardedRcpFixture 16
    validateIrToAir .strict ir ir air w = false :=
  validateIrToAir_false_of_ret_err_computeVlk _ _ _ _ _ _ (by decide) (by decide) rfl rfl rfl rfl rfl

/-- Phase 3 control: unguarded `fdiv` with `arcp` (`fmf = 16`) under `fastMath` is rejected. -/
theorem neg_unguarded_rcp_arcp_rejected :
    let ir := mkTestIr
      #[{ result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .rcp 0 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }]
      #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      1 #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
    let air : AirModule :=
      { isVs := false, numGlobals := 0, numFunctions := 0, globals := #[]
        constants := #[.cUndef 0, .cF32 bitsOneF32]
        params := #[.input 0 4 1 none]
        outFieldCount := 1
        blocks := #[[
          { result := some 3, op := .binop 4 1 2 16 },
          { result := some 4, op := .insertVal 0 3 0 },
          { result := none, op := .ret 4 }
        ]] }
    let w := mkTestWitness #[some 0] #[some 2, some 3, none] #[0x1, 0x1, 0x1]
    validateIrToAir .fastMath ir ir air w = false :=
  validateIrToAir_false_of_ret_err_computeVlk _ _ _ _ _ _ (by decide) (by decide) rfl rfl rfl rfl rfl

/-- Phase 3 control: FXC `trunc(x)` feeding `Round` + `FloatToInt` accepts direct `fptosi(x)`. -/
theorem pos_fxc_trunc_mova_direct_fptosi_accepted :
    let x : SymS := .leaf (.input 0 0)
    let frc : SymS := .un .ffrc x
    let negFrc : SymS := .un .fneg frc
    let flr : SymS := .bin (.fbin .add true) x negFrc
    let nz : SymS := .bin .slt negFrc frc
    let lt0 : SymS := .bin .slt x (.un .fneg x)
    let tr : SymS := .tri .fma lt0 nz flr
    let irSym := symIrUnaryLane .fastMath .floatToInt .float32 (.un .fround tr)
    let airSym := symAirCastLane 4 2 x
    (irSym == airSym) = true := by
  decide

/-- Phase 3 control: non-`trunc` `FloatToInt(x)` lowered directly to `fptosi(x)` without `fast_round` is rejected. -/
theorem neg_non_trunc_mova_direct_fptosi_rejected :
    let x : SymS := .leaf (.input 0 0)
    let irSym := symIrUnaryLane .fastMath .floatToInt .float32 x
    let airSym := symAirCastLane 4 2 x
    (irSym == airSym) = false := by
  decide

private def mkF16AluFixture (cBits : F16Bits) (mulOpCode : Nat) (useF32Mul : Bool := false) :
    IrModule × AirModule × TranslationWitness :=
  let ir0 := mkTestIr
    #[{ result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
      { result := 1, ty := ⟨.float16, 1⟩, dead := false, payload := .unaryOp .castF32ToF16 0 },
      { result := 2, ty := ⟨.float16, 1⟩, dead := false, payload := .constFloat bitsHalfF32 },
      { result := 3, ty := ⟨.float16, 1⟩, dead := false, payload := .binaryOp .mul 1 2 },
      { result := 4, ty := ⟨.float16, 1⟩, dead := false, payload := .binaryOp .add 3 2 },
      { result := 5, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .castF16ToF32 4 },
      { result := 6, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 5 }]
    #[{ id := 0, insts := [0, 1, 2, 3, 4, 5, 6], term := .ret }]
    1 #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
  let ir := { ir0 with inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 4, d3dType := none }] }
  if !useF32Mul then
    -- constants: 0=undefOut, 1=cF16 cBits; param: 2=in0 (scalar f32)
    let air : AirModule :=
      { isVs := false, numGlobals := 0, numFunctions := 0, globals := #[]
        constants := #[.cUndef 0, .cF16 cBits]
        params := #[.input 0 4 1 none]
        outFieldCount := 1
        blocks := #[[
          { result := some 3, op := .cast 2 7 4 1 },
          { result := some 4, op := .binop mulOpCode 3 1 31 },
          { result := some 5, op := .binop 0 4 1 31 },
          { result := some 6, op := .cast 5 8 5 1 },
          { result := some 7, op := .insertVal 0 6 0 },
          { result := none, op := .ret 7 }
        ]] }
    let w := mkTestWitness #[some 0] #[some 2, some 3, some 1, some 4, some 5, some 6, none]
      #[0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1]
    (ir, air, w)
  else
    -- Missing fptrunc: runs fmul/fadd in raw float32 using cF32 instead of cF16.
    let air : AirModule :=
      { isVs := false, numGlobals := 0, numFunctions := 0, globals := #[]
        constants := #[.cUndef 0, .cF32 bitsHalfF32]
        params := #[.input 0 4 1 none]
        outFieldCount := 1
        blocks := #[[
          { result := some 4, op := .binop 2 2 1 31 },
          { result := some 5, op := .binop 0 4 1 31 },
          { result := some 6, op := .insertVal 0 5 0 },
          { result := none, op := .ret 6 }
        ]] }
    let w := mkTestWitness #[some 0] #[some 2, some 2, some 1, some 4, some 5, some 5, none]
      #[0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1]
    (ir, air, w)

/-- Opt 1 `_pp` control: native `float16` `fmul` + `fadd half` with exact `cF16` 0.5h is accepted. -/
theorem pos_f16_alu_block_accepted :
    let (ir, air, w) := mkF16AluFixture bitsHalfF16 2
    (match checkBlockEquivWithReason .fastMath ir air w (computeAvailIn ir w) (fun _ _ => 0) 0 with
     | .ok () => true | .error _ => false) = true := rfl

/-- Opt 1 `_pp` control: mismatched `cF16` constant bits are rejected. -/
theorem neg_f16_const_mismatch_rejected :
    let (ir, air, w) := mkF16AluFixture bitsOneF16 2
    validateIrToAir .fastMath ir ir air w = false :=
  validateIrToAir_false_of_ret_err_computeVlk _ _ _ _ _ _ (by decide) (by decide) rfl rfl rfl rfl rfl

/-- Opt 1 `_pp` control: bypassing `fptrunc` to evaluate a `float16` IR cluster in `float32` is rejected. -/
theorem neg_f16_alu_missing_fptrunc_rejected :
    let (ir, air, w) := mkF16AluFixture bitsHalfF16 2 true
    validateIrToAir .fastMath ir ir air w = false :=
  validateIrToAir_false_of_ret_err_computeVlk _ _ _ _ _ _ (by decide) (by decide) rfl rfl rfl rfl rfl

end Dxmt9AirValidator
