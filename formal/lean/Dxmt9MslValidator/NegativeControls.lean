import Dxmt9MslValidator.OptOracle
import Dxmt9MslValidator.OptValidator
import Dxmt9MslValidator.AbiContract
import Dxmt9MslValidator.AbiValidator
import Dxmt9MslValidator.MslAbi
import Dxmt9MslValidator.MslLang
import Dxmt9MslValidator.MslValidator
import Dxmt9MslValidator.PpNarrowValidator

/-!
# Certified MSL & SSA Front-End Validator — Negative Controls (`F-SHADER-4.4`)

14 machine-checked refutation theorems verifying that `validateIrToMsl`,
`validateIrOpt`, `validateAbiContract`, and `validateAbiTransform` reject
every class of translation corruption across Items 1, 2, and 3.
-/

namespace Dxmt9MslValidator

open Dxmt9AirValidator

private def baseEmptyIr (isVs : Bool := false) : IrModule :=
  { isVs := isVs
    major := 3, minor := 0
    inputs := #[], outputs := #[], samplers := #[], scratchCounts := #[]
    defFloats := [], blocks := #[], insts := #[]
    extraVsPosField := none, extraFsColorField := none, outFieldCount := 0
    maxConstIdx := 31, hasRuntimeConstWrites := false
    useDirectBanks := false, useCompactInt := false
    isRawBufferPull := false, vertexDefaultStride := 0, vertexStreamStrides := #[] }

private def baseAbiDecl (isVs : Bool := false) : MslAbiDecl :=
  { isVs := isVs, colorOutputCount := 1, halfColorOutputMask := 0
    writesDepth := false, multisampleMaskActive := false
    hasPointCoord := false, hasVFace := false
    useFunctionConstants := false, usesDirectBanks := false, usesCompactInt := false
    params := #[], outFields := #[], predeclared := [] }

private theorem forIn_except_unit_bind (bs : List Nat) (p : Nat → Bool) (msg : Nat → String)
    (k : Except String Unit)
    (hk : (match k with | .ok () => true | .error _ => false) = false) :
    (match (do
      forIn bs PUnit.unit fun b _ =>
        if p b then do
          throw (msg b)
          pure (ForInStep.yield PUnit.unit)
        else pure (ForInStep.yield PUnit.unit)
      k) with | .ok () => true | .error _ => false) = false := by
  induction bs with
  | nil =>
    simp only [List.forIn_nil, Bind.bind, Pure.pure, Except.bind, Except.pure]
    exact hk
  | cons b rest ih =>
    simp only [List.forIn_cons, Bind.bind, Pure.pure, Except.bind, Except.pure]
    cases p b with
    | true => rfl
    | false => exact ih

private theorem validateIrToMsl_false_of_stmt_err (mm : MathMode) (ir : IrModule) (prog : MslProgram)
    (hStmt : ∀ vlk,
      (∀ b ∈ List.range ir.blocks.size, checkIrVlkBlock ir vlk b = true) →
      (match checkMslStmtBlock mm ir vlk prog.abi prog with
        | .ok () => true | .error _ => false) = false) :
    validateIrToMsl mm ir prog = false := by
  unfold validateIrToMsl validateIrToMslWithReason
  cases ir.blocks.isEmpty
  · simp only [Bool.false_eq_true, ↓reduceIte]
    cases (!checkEntryNoPhi ir)
    · simp only [Bool.false_eq_true, ↓reduceIte]
      cases validateMslBindingsWithReason ir prog.abi with
      | error _ => rfl
      | ok u =>
        cases u
        by_cases hAll : ∀ b ∈ List.range ir.blocks.size, checkIrVlkBlock ir (vlkAt (computeVlkTable ir)) b = true
        · exact forIn_except_unit_bind (List.range ir.blocks.size)
            (fun b => !checkIrVlkBlock ir (vlkAt (computeVlkTable ir)) b)
            (fun b => toString "vlk verification failed at block " ++ toString b)
            (checkMslStmtBlock mm ir (vlkAt (computeVlkTable ir)) prog.abi prog)
            (hStmt _ hAll)
        · have hEx : ∃ b ∈ List.range ir.blocks.size, checkIrVlkBlock ir (vlkAt (computeVlkTable ir)) b = false := by
            by_cases h : ∃ b ∈ List.range ir.blocks.size, checkIrVlkBlock ir (vlkAt (computeVlkTable ir)) b = false
            · exact h
            · exfalso; apply hAll; intro b hb
              cases hc : checkIrVlkBlock ir (vlkAt (computeVlkTable ir)) b
              · exact False.elim (h ⟨b, hb, hc⟩)
              · rfl
          have hForErr : ∀ (bs : List Nat) (p : Nat → Bool) (msg : Nat → String) (k : Except String Unit),
              (∃ b ∈ bs, p b = true) →
              (match (do
                forIn bs PUnit.unit fun b _ =>
                  if p b then do
                    throw (msg b)
                    pure (ForInStep.yield PUnit.unit)
                  else pure (ForInStep.yield PUnit.unit)
                k) with | .ok () => true | .error _ => false) = false := by
            intro bs p msg k hE
            induction bs with
            | nil => rcases hE with ⟨_, hm, _⟩; cases hm
            | cons x xs ih =>
              simp only [List.forIn_cons, Bind.bind, Pure.pure, Except.bind, Except.pure]
              cases hpx : p x with
              | true => rfl
              | false =>
                apply ih
                rcases hE with ⟨b, hm, hpb⟩
                rcases List.mem_cons.mp hm with rfl | hm'
                · rw [hpx] at hpb; cases hpb
                · exact ⟨b, hm', hpb⟩
          exact hForErr _ _ _ _ (by rcases hEx with ⟨b, hb, hbf⟩; exact ⟨b, hb, by simp [hbf]⟩)
    · rfl
  · rfl

-- 1. Missing edge-PHI copy on branch 0 -> 1.
theorem buggy_msl_missing_edge_phi_copy_rejected :
    let ir : IrModule := { baseEmptyIr with
      blocks := #[
        { id := 0, insts := [0], term := .br 1 },
        { id := 1, insts := [1], term := .ret }
      ]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .phi [(0, 0)] }
      ] }
    let prog : MslProgram := {
      abi := { baseAbiDecl with predeclared := [1] }
      body := [
        .block 0 [.assign 0 ⟨.float32, 1⟩ false (.constFloat bitsOneF32)],
        .block 1 [],
        .returnStmt
      ] }
    validateIrToMsl .strict ir prog = false := by
  exact validateIrToMsl_false_of_stmt_err .strict _ _ fun _ _ => rfl

-- 2. Un-hoisted nested variable used outside its defining `ifStmt` scope.
theorem buggy_msl_unhoisted_nested_var_rejected :
    let ir : IrModule := { baseEmptyIr with
      blocks := #[
        { id := 0, insts := [0], term := .condBr 0 1 2 },
        { id := 1, insts := [1], term := .br 2 },
        { id := 2, insts := [2], term := .ret }
      ]
      insts := #[
        { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .neg 1 }
      ] }
    let prog : MslProgram := {
      abi := { baseAbiDecl with predeclared := [] }
      body := [
        .block 0 [.assign 0 ⟨.bool, 1⟩ false (.constBool true)],
        .ifStmt 0 [.block 1 [.assign 1 ⟨.float32, 1⟩ false (.constFloat bitsOneF32)]] [] [],
        .block 2 [.assign 2 ⟨.float32, 1⟩ false (.unaryOp (.ir .neg) 1)],
        .returnStmt
      ] }
    validateIrToMsl .strict ir prog = false := by
  exact validateIrToMsl_false_of_stmt_err .strict _ _ fun _ _ => rfl

-- 3. Wrong `BreakNode` exit target (unconditional break mismatch).
theorem buggy_msl_wrong_break_exit_rejected :
    let ir : IrModule := { baseEmptyIr with
      blocks := #[
        { id := 0, insts := [0], term := .condBr 0 1 2 },
        { id := 1, insts := [], term := .br 2 },
        { id := 2, insts := [], term := .ret }
      ]
      insts := #[
        { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true }
      ] }
    let prog : MslProgram := {
      abi := baseAbiDecl
      body := [
        .loopStmt 0 2 [.assign 0 ⟨.bool, 1⟩ false (.constBool true)] (some 0) [] [
          .block 1 [],
          .breakStmt none [(99, 0)]
        ],
        .block 2 [],
        .returnStmt
      ] }
    validateIrToMsl .strict ir prog = false := by
  decide

-- 4. `callRetStmt true` inside a loop whose enclosing `callStmt` lacks `retFlag`.
theorem buggy_msl_callret_in_loop_missing_retflag_rejected :
    let ir : IrModule := { baseEmptyIr with
      blocks := #[
        { id := 0, insts := [0], term := .condBr 0 1 2 },
        { id := 1, insts := [], term := .br 2 },
        { id := 2, insts := [], term := .ret }
      ]
      insts := #[
        { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true }
      ] }
    let prog : MslProgram := {
      abi := baseAbiDecl
      body := [
        .callStmt 0 2 false [
          .loopStmt 0 2 [.assign 0 ⟨.bool, 1⟩ false (.constBool true)] (some 0) [] [
            .callRetStmt true
          ]
        ]
      ] }
    validateIrToMsl .strict ir prog = false := by
  decide

-- 5. `sincosPair` whose `Sin` and `Cos` read different operands.
theorem buggy_msl_sincos_operand_mismatch_rejected :
    let ir : IrModule := { baseEmptyIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsTwoF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .sin 0 },
        { result := 3, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .cos 1 }
      ] }
    let prog : MslProgram := {
      abi := baseAbiDecl
      body := [
        .block 0 [
          .assign 0 ⟨.float32, 1⟩ false (.constFloat bitsOneF32),
          .assign 1 ⟨.float32, 1⟩ false (.constFloat bitsTwoF32),
          .sincosPair 2 3 ⟨.float32, 1⟩ false false 0
        ],
        .returnStmt
      ] }
    validateIrToMsl .strict ir prog = false := by
  exact validateIrToMsl_false_of_stmt_err .strict _ _ fun _ _ => rfl

-- 6. Unguarded fast `RCP` emitted on a value not proven `>= 1e-6f`.
theorem buggy_msl_unguarded_fast_rcp_rejected :
    let ir : IrModule := { baseEmptyIr with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 0, d3dType := none }]
      blocks := #[{ id := 0, insts := [0, 1], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .rcp 0 }
      ] }
    let prog : MslProgram := {
      abi := baseAbiDecl
      body := [
        .block 0 [
          .assign 0 ⟨.float32, 1⟩ false (.loadInput 0),
          .assign 1 ⟨.float32, 1⟩ false (.unaryOp .rcpFast 0)
        ],
        .returnStmt
      ] }
    validateIrToMsl .fastMath ir prog = false := by
  apply validateIrToMsl_false_of_stmt_err .fastMath
  intro vlk hVlk
  have h0 := hVlk 0 (by decide)
  have hv0 : vlk 0 0 = 0 := by
    cases hv : vlk 0 0 with
    | zero => rfl
    | succ n =>
      unfold checkIrVlkBlock at h0
      simp [baseEmptyIr, splitIrPhis, bne, hv,
        show (ScalarType.float32 == ScalarType.float32) = true from rfl] at h0
  simp [checkMslStmtBlock, checkMslStmts, checkBlockActionsWithTerm,
    checkBlockActionsLoop, checkMslExpr, baseAbiDecl,
    MslScope.inScope, MslScope.declareLocal, mslExprReads, hv0]
  rfl

-- 7. Metal buffer slot collision (`vsConsts` and `ffpVs` both claiming slot 0).
theorem buggy_msl_buffer_slot_collision_rejected :
    let ir := baseEmptyIr true
    let decl : MslAbiDecl := { baseAbiDecl true with
      params := #[.buf .vsConsts 0 0, .buf .ffpVs 0 0] }
    validateMslBindings ir decl = false := by
  decide

-- 8. `floatToIntRaw` emitted on an unrounded input (missing `round(...)`).
theorem buggy_msl_floatToInt_raw_unrounded_rejected :
    let ir : IrModule := { baseEmptyIr with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 0, d3dType := none }]
      blocks := #[{ id := 0, insts := [0, 1], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.int32, 1⟩, dead := false, payload := .unaryOp .floatToInt 0 }
      ] }
    let prog : MslProgram := {
      abi := baseAbiDecl
      body := [
        .block 0 [
          .assign 0 ⟨.float32, 1⟩ false (.loadInput 0),
          .assign 1 ⟨.int32, 1⟩ false (.unaryOp .floatToIntRaw 0)
        ],
        .returnStmt
      ] }
    validateIrToMsl .strict ir prog = false := by
  exact validateIrToMsl_false_of_stmt_err .strict _ _ fun _ _ => rfl

-- 9. Optimizer `Pow(x, 3)` expansion rejected when base is NOT proven `>= 0`.
theorem buggy_opt_unguarded_pow3_negative_base_rejected :
    let vlk : Nat → Nat → Nat := fun _ _ => 0
    let x := SymS.leaf (.var 0 0)
    normOptBinary vlk .strict .pow x (.leaf (.f32 bitsThreeF32)) =
      .bin .pow x (.leaf (.f32 bitsThreeF32)) := by
  rfl

-- 10. Optimizer `rcp(rsq(x)) -> sqrt(x)` rejected when `x` is NOT proven `>= 0`.
theorem buggy_opt_unguarded_rcp_rsq_rejected :
    let vlk : Nat → Nat → Nat := fun _ _ => 0
    let x := SymS.leaf (.var 0 0)
    normOptUnary vlk .rcpStrict (.un .frsq x) = .un .rcpStrict (.un .frsq x) := by
  rfl

-- 11. Wrong Pass 3 dead-branch fold (folding `condBr true 1 2` to `br 2`).
theorem buggy_opt_wrong_dead_branch_fold_rejected :
    let preIr : IrModule := { baseEmptyIr with
      blocks := #[
        { id := 0, insts := [0], term := .condBr 0 1 2 },
        { id := 1, insts := [], term := .ret },
        { id := 2, insts := [], term := .ret }
      ]
      insts := #[
        { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true }
      ] }
    let postIr : IrModule := { baseEmptyIr with
      blocks := #[
        { id := 0, insts := [], term := .br 1 },
        { id := 1, insts := [], term := .ret }
      ]
      insts := #[] }
    let w : OptWitness := {
      postToPreBlock := #[0, 2]
      postToPreVal := #[]
      demandedPost := #[]
      domPre := #[[0], [0, 1], [0, 2]] }
    validateIrOpt .strict preIr postIr w = false := by
  decide

-- 12. Dropped live demanded lane on `StoreOutput`.
theorem buggy_opt_dropped_live_lane_rejected :
    let postIr : IrModule := { baseEmptyIr with
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }]
      blocks := #[{ id := 0, insts := [0, 1], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false,
          payload := .constFloat4 bitsOneF32 bitsOneF32 bitsOneF32 bitsOneF32 },
        { result := 1, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 0 }
      ] }
    checkDemandedClosure postIr #[0x7, 0] = false := by
  decide

-- 13. ABI `halfSampleSafeMask` overlapping `sampledDepthUsedMask` rejected (`R-VERIF-31`).
theorem buggy_abi_half_depth_overlap_rejected :
    let cfg : AbiInputConfig := {
      isVs := false, major := 3, isRawBufferPull := false, useDirectBanks := false,
      useCompactInt := false, useFunctionConstants := false, forceWhiteSamplerMask := 0,
      boundTextureMask := 1, sampledDepthMask := 1, shadowCompareMask := 0,
      halfSampleSafeMask := 1, fetch4SamplerMask := 0, x8AlphaOneMask := 0,
      flipSample2D := false, samplerLodBias := false, fusedTileInputCount := 0,
      fusedTilePairs := [], flipY := false, halfPixelFixup := false, clipPlaneMask := 0,
      clampPointSize := false, alphaTestActive := false, fogActive := false, fogMode := 0,
      colorOutputCount := 1, halfColorOutputMask := 0, writesDepth := false,
      multisampleMaskActive := false, hasPointCoordInput := false }
    let abi : AbiContractSummary := {
      usedSamplerMask := 1, sampledDepthUsedMask := 1, shadowCompareUsedMask := 0,
      fetch4SamplerMask := 0, halfSampleSafeMask := 1, usedVsBankMask := 0, usedPsBankMask := 0,
      usesFsVolatile := false, usesDrawVolatile := false, usesSamplerLodBias := false,
      useFunctionConstants := false, writesDepth := false, multisampleMaskActive := false,
      colorOutputCount := 1, halfColorOutputMask := 0 }
    validateAbiContract cfg (baseEmptyIr false) abi = false := by
  decide

-- 14. ABI ordering bug: PS `storeOutput` emitted BEFORE alpha-test `discard`.
theorem buggy_abi_fog_before_alpha_test_rejected :
    let cfg : AbiInputConfig := {
      isVs := false, major := 3, isRawBufferPull := false, useDirectBanks := false,
      useCompactInt := false, useFunctionConstants := false, forceWhiteSamplerMask := 0,
      boundTextureMask := 0, sampledDepthMask := 0, shadowCompareMask := 0,
      halfSampleSafeMask := 0, fetch4SamplerMask := 0, x8AlphaOneMask := 0,
      flipSample2D := false, samplerLodBias := false, fusedTileInputCount := 0,
      fusedTilePairs := [], flipY := false, halfPixelFixup := false, clipPlaneMask := 0,
      clampPointSize := false, alphaTestActive := true, fogActive := true, fogMode := 1,
      colorOutputCount := 1, halfColorOutputMask := 0, writesDepth := false,
      multisampleMaskActive := false, hasPointCoordInput := false }
    let midIr : IrModule := { baseEmptyIr false with
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }]
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false,
          payload := .constFloat4 bitsOneF32 bitsOneF32 bitsOneF32 bitsOneF32 },
        { result := 1, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 0 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .discard none }
      ] }
    checkPsAlphaTestOrdering cfg midIr = false := by
  decide

-- 15. Corrupted constant fold (`1.0 + 2.0` folded to `999.0`) rejected by `validateIrOpt`.
theorem buggy_opt_corrupted_const_fold_rejected :
    let preIr : IrModule := { baseEmptyIr with
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsTwoF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .add 0 1 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 2 }
      ] }
    let postIr : IrModule := { baseEmptyIr with
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
      blocks := #[{ id := 0, insts := [0, 1], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x4479c000 },
        { result := 1, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 0 }
      ] }
    let w : OptWitness := {
      postToPreBlock := #[0]
      postToPreVal := #[some 2, none]
      demandedPost := #[1, 0]
      domPre := #[[0]] }
    validateIrOpt .strict preIr postIr w = false := by
  decide

-- 16. Positive control: exact `Div(x, -4.0) -> Mul(x, -0.25)` accepted by `validateIrOpt`.
theorem pos_opt_div_neg_pow2_accepted :
    let preIr : IrModule := { baseEmptyIr with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 4, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0xc0800000 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .div 0 1 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 2 }
      ] }
    let postIr : IrModule := { baseEmptyIr with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 4, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0xbe800000 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .mul 0 1 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 2 }
      ] }
    let w : OptWitness := {
      postToPreBlock := #[0]
      postToPreVal := #[some 0, none, some 2, none]
      demandedPost := #[1, 1, 1, 0]
      domPre := #[[0]] }
    validateIrOpt .strict preIr postIr w = true := by
  decide

-- 17. Negative control: inexact `Div(x, 3.0) -> Mul(x, 0x3eaaaaab)` rejected.
theorem buggy_opt_div_non_pow2_rejected :
    let preIr : IrModule := { baseEmptyIr with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 4, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x40400000 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .div 0 1 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 2 }
      ] }
    let postIr : IrModule := { baseEmptyIr with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 4, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x3eaaaaab },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .mul 0 1 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 2 }
      ] }
    let w : OptWitness := {
      postToPreBlock := #[0]
      postToPreVal := #[some 0, none, some 2, none]
      demandedPost := #[1, 1, 1, 0]
      domPre := #[[0]] }
    validateIrOpt .strict preIr postIr w = false := by
  decide

-- 18. Negative control: `Div(x, 2^127)` (`0x7f000000`, exp=254, subnormal recip) rejected.
theorem buggy_opt_div_subnormal_recip_pow2_rejected :
    let preIr : IrModule := { baseEmptyIr with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 4, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x7f000000 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .div 0 1 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 2 }
      ] }
    let postIr : IrModule := { baseEmptyIr with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 4, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x00000000 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .mul 0 1 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 2 }
      ] }
    let w : OptWitness := {
      postToPreBlock := #[0]
      postToPreVal := #[some 0, none, some 2, none]
      demandedPost := #[1, 1, 1, 0]
      domPre := #[[0]] }
    validateIrOpt .strict preIr postIr w = false := by
  decide

-- 19. Positive control: `POW_NEG_HALF` (`rsqrt(abs(x))`) accepted for `Pow(x, -0.5)`.
theorem pos_msl_pow_neg_half_accepted :
    let ir : IrModule := { baseEmptyIr with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 4, d3dType := none }]
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsNegHalfF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .pow 0 1 }
      ] }
    let inst := ir.insts[2]!
    checkMslExpr .fastMath ir (fun _ _ => 0) baseAbiDecl inst (.binaryOp .powNegHalf 0 1) = true ∧
    checkMslExpr .fastMath ir (fun _ _ => 0) baseAbiDecl inst (.binaryOp .powNegThreeHalves 0 1) = false := by
  decide

-- 20. Positive & negative controls: `POW_NEG_THREE_HALVES` accepted only for `-1.5f`.
theorem pos_and_neg_msl_pow_neg_three_halves :
    let ir : IrModule := { baseEmptyIr with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 4, d3dType := none }]
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsNegThreeHalvesF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .pow 0 1 }
      ] }
    let inst := ir.insts[2]!
    checkMslExpr .fastMath ir (fun _ _ => 0) baseAbiDecl inst (.binaryOp .powNegThreeHalves 0 1) = true ∧
    checkMslExpr .fastMath ir (fun _ _ => 0) baseAbiDecl inst (.binaryOp .powNegHalf 0 1) = false := by
  decide

private def baseAbiCfgNoFlags : AbiInputConfig := {
  isVs := false, major := 3, isRawBufferPull := false, useDirectBanks := false,
  useCompactInt := false, useFunctionConstants := false, forceWhiteSamplerMask := 0,
  boundTextureMask := 0, sampledDepthMask := 0, shadowCompareMask := 0,
  halfSampleSafeMask := 0, fetch4SamplerMask := 0, x8AlphaOneMask := 0,
  flipSample2D := false, samplerLodBias := false, fusedTileInputCount := 0,
  fusedTilePairs := [], flipY := false, halfPixelFixup := false, clipPlaneMask := 0,
  clampPointSize := false, alphaTestActive := false, fogActive := false, fogMode := 0,
  colorOutputCount := 0, halfColorOutputMask := 0, writesDepth := false,
  multisampleMaskActive := false, hasPointCoordInput := false }

-- 21. F14: ABI transform rejects mutated binary opcode on a mapped instruction.
theorem buggy_abi_mutated_binary_op_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsTwoF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .add 0 1 }
      ] }
    let midIr : IrModule := { preIr with
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsTwoF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .mul 0 1 }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, some 1, some 2], midToPreBlock := #[some 0] }
    validateAbiTransform .strict baseAbiCfgNoFlags preIr midIr aw = false := by
  decide

-- 22. F14: ABI transform rejects swapped operands on a mapped instruction.
theorem buggy_abi_swapped_operand_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsTwoF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .sub 0 1 }
      ] }
    let midIr : IrModule := { preIr with
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsTwoF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .sub 1 0 }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, some 1, some 2], midToPreBlock := #[some 0] }
    validateAbiTransform .strict baseAbiCfgNoFlags preIr midIr aw = false := by
  decide

-- 23. F14: ABI transform rejects killing a non-allowlisted live pre-ABI instruction.
theorem buggy_abi_killed_non_allowlisted_op_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsTwoF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .add 0 1 }
      ] }
    let midIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsTwoF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := true, payload := .binaryOp .add 0 1 }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, some 1, some 2], midToPreBlock := #[some 0] }
    validateAbiTransform .strict baseAbiCfgNoFlags preIr midIr aw = false := by
  decide

-- 24. F14: ABI transform rejects synthesized storeOutput in a non-ret block.
theorem buggy_abi_synthesized_store_in_non_ret_block_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0 }]
      blocks := #[
        { id := 0, insts := [0], term := .br 1 },
        { id := 1, insts := [], term := .ret }
      ]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 }
      ] }
    let midIr : IrModule := { preIr with
      blocks := #[
        { id := 0, insts := [0, 1], term := .br 1 },
        { id := 1, insts := [], term := .ret }
      ]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 0 }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, none], midToPreBlock := #[some 0, some 1] }
    validateAbiTransform .strict baseAbiCfgNoFlags preIr midIr aw = false := by
  decide

-- 25. F14: ABI transform rejects intra-block use-before-def in midIr.
theorem buggy_abi_intra_block_use_before_def_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      blocks := #[{ id := 0, insts := [0, 1], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .neg 0 }
      ] }
    let midIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [1, 0], term := .ret }] }
    let aw : AbiWitness := { midToPreVal := #[some 0, some 1], midToPreBlock := #[some 0] }
    validateAbiTransform .strict baseAbiCfgNoFlags preIr midIr aw = false := by
  decide

-- 26. F27: OptValidator rejects POST IR intra-block use-before-def.
theorem buggy_opt_post_use_before_def_rejected :
    let ir : IrModule := { baseEmptyIr false with
      blocks := #[{ id := 0, insts := [1, 0], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .neg 0 }
      ] }
    let w : OptWitness := {
      postToPreBlock := #[0]
      postToPreVal := #[some 0, some 1]
      demandedPost := #[1, 1]
      domPre := #[[0]] }
    validateIrOpt .strict ir ir w = false := by
  decide

-- 27. F27: OptValidator rejects self-referencing non-phi cycle.
theorem buggy_opt_post_self_cycle_rejected :
    let ir : IrModule := { baseEmptyIr false with
      blocks := #[{ id := 0, insts := [0, 1], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .dp4 1 0 }
      ] }
    let w : OptWitness := {
      postToPreBlock := #[0]
      postToPreVal := #[some 0, some 1]
      demandedPost := #[15, 1]
      domPre := #[[0]] }
    validateIrOpt .strict ir ir w = false := by
  decide

-- 28. F26: AbiValidator rejects unauthorized synthesized discard in return block.
theorem buggy_abi_unauth_synth_discard_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      blocks := #[{ id := 0, insts := [0], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true }
      ] }
    let midIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true },
        { result := 1, ty := ⟨.void, 0⟩, dead := false, payload := .discard (some 0) }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, none], midToPreBlock := #[some 0] }
    validateAbiTransform .strict baseAbiCfgNoFlags preIr midIr aw = false := by
  decide

-- 29. F26: AbiValidator rejects mutated maxConstIdx declaration in midIr.
theorem buggy_abi_decl_maxconst_mismatch_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      maxConstIdx := 223
      blocks := #[{ id := 0, insts := [], term := .ret }] }
    let midIr : IrModule := { preIr with maxConstIdx := 222 }
    let aw : AbiWitness := { midToPreVal := #[], midToPreBlock := #[some 0] }
    validateAbiTransform .strict baseAbiCfgNoFlags preIr midIr aw = false := by
  decide

-- 30. W0.3: PS sample missing required float R one-fill (r,1,1,1) rejected.
theorem buggy_abi_missing_float_r_one_fill_rejected :
    let cfg : AbiInputConfig := { baseAbiCfgNoFlags with
      boundTextureMask := 1, floatRtOneFillPacked := 1 }
    let preIr : IrModule := { baseEmptyIr false with
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }]
      samplers := #[{ index := 0, texType := .twoD, isDepth := false, isShadow := false, isHalf := false, fusedTileSlot := none }]
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 2⟩, dead := false, payload := .constFloat4 0 0 0 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let midIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 3, 4], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 2⟩, dead := false, payload := .constFloat4 0 0 0 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := true, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 2, ty := ⟨.void, 0⟩, dead := true, payload := .storeOutput 0 1 },
        { result := 3, ty := ⟨.float32, 4⟩, dead := false, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 4, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 3 }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, some 1, some 2, none, none], midToPreBlock := #[some 0] }
    validateAbiTransform .strict cfg preIr midIr aw = false := by
  decide

-- 31. W0.3: PS sample with RG one-fill when R one-fill is required is rejected.
theorem buggy_abi_swapped_r_rg_one_fill_rejected :
    let cfg : AbiInputConfig := { baseAbiCfgNoFlags with
      boundTextureMask := 1, floatRtOneFillPacked := 1 }
    let preIr : IrModule := { baseEmptyIr false with
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }]
      samplers := #[{ index := 0, texType := .twoD, isDepth := false, isShadow := false, isHalf := false, fusedTileSlot := none }]
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 2⟩, dead := false, payload := .constFloat4 0 0 0 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let midIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 3, 4, 5, 6, 7, 8], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 2⟩, dead := false, payload := .constFloat4 0 0 0 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := true, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 2, ty := ⟨.void, 0⟩, dead := true, payload := .storeOutput 0 1 },
        { result := 3, ty := ⟨.float32, 4⟩, dead := false, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 4, ty := ⟨.float32, 1⟩, dead := false, payload := .extractLane 3 0 },
        { result := 5, ty := ⟨.float32, 1⟩, dead := false, payload := .extractLane 3 1 },
        { result := 6, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 7, ty := ⟨.float32, 4⟩, dead := false, payload := .constructVec 4 5 6 6 4 },
        { result := 8, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 7 }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, some 1, some 2, none, none, none, none, none, none], midToPreBlock := #[some 0] }
    validateAbiTransform .strict cfg preIr midIr aw = false := by
  decide

-- 32. W0.3: VS VTF SampleTex kill without active x8/float one-fill is rejected.
theorem buggy_abi_vs_sample_kill_without_one_fill_rejected :
    let cfg : AbiInputConfig := { baseAbiCfgNoFlags with
      isVs := true, boundTextureMask := 0, floatRtOneFillPacked := 0 }
    let preIr : IrModule := { baseEmptyIr true with
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }]
      samplers := #[{ index := 0, texType := .twoD, isDepth := false, isShadow := false, isHalf := false, fusedTileSlot := none }]
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 2⟩, dead := false, payload := .constFloat4 0 0 0 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let midIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 3, 4], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 2⟩, dead := false, payload := .constFloat4 0 0 0 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := true, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 2, ty := ⟨.void, 0⟩, dead := true, payload := .storeOutput 0 1 },
        { result := 3, ty := ⟨.float32, 4⟩, dead := false, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 4, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 3 }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, some 1, some 2, none, none], midToPreBlock := #[some 0] }
    validateAbiTransform .strict cfg preIr midIr aw = false := by
  decide

-- 33. W0.3: Valid VS VTF SampleTex rewrite with float R one-fill (global slot 16) is accepted.
theorem pos_abi_vs_sample_float_r_one_fill_accepted :
    let cfg : AbiInputConfig := { baseAbiCfgNoFlags with
      isVs := true, floatRtOneFillPacked := (1 <<< 32) }
    let preIr : IrModule := { baseEmptyIr true with
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }]
      outFieldCount := 1
      samplers := #[{ index := 0, texType := .twoD, isDepth := false, isShadow := false, isHalf := false, fusedTileSlot := none }]
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 2⟩, dead := false, payload := .constFloat4 0 0 0 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let midIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 3, 4, 5, 6, 7], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 2⟩, dead := false, payload := .constFloat4 0 0 0 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := true, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 2, ty := ⟨.void, 0⟩, dead := true, payload := .storeOutput 0 1 },
        { result := 3, ty := ⟨.float32, 4⟩, dead := false, payload := .sampleTex 0 .plain 0 none none none false false false none },
        { result := 4, ty := ⟨.float32, 1⟩, dead := false, payload := .extractLane 3 0 },
        { result := 5, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 6, ty := ⟨.float32, 4⟩, dead := false, payload := .constructVec 4 5 5 5 4 },
        { result := 7, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 6 }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, some 1, some 2, none, none, none, none, none], midToPreBlock := #[some 0] }
    validateAbiTransform .strict cfg preIr midIr aw = true := by
  decide

-- 34. Reordered VS outputs (`Color` before `Position` in preIr, canonical `Position` first in midIr) preserve provenance.
theorem pos_abi_reordered_vs_position_accepted :
    let cfg : AbiInputConfig := { baseAbiCfgNoFlags with isVs := true, halfPixelFixup := false }
    let preIr : IrModule := { baseEmptyIr true with
      outputs := #[
        { id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 },
        { id := 1, ty := ⟨.float32, 4⟩, outFieldIdx := 1, semTag := 1, semIdx := 0 }
      ]
      outFieldCount := 2
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 1 2 3 4 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 5 6 7 8 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 0 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 1 1 }
      ] }
    let midIr : IrModule := { preIr with
      outputs := #[
        { id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 1, semIdx := 0 },
        { id := 1, ty := ⟨.float32, 4⟩, outFieldIdx := 1, semTag := 2, semIdx := 0 }
      ]
      outFieldCount := 2
      blocks := #[{ id := 0, insts := [0, 1, 4, 5], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 1 2 3 4 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 5 6 7 8 },
        { result := 2, ty := ⟨.void, 0⟩, dead := true, payload := .storeOutput 0 0 },
        { result := 3, ty := ⟨.void, 0⟩, dead := true, payload := .storeOutput 1 1 },
        { result := 4, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 },
        { result := 5, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 1 0 }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, some 1, some 2, some 3, none, none], midToPreBlock := #[some 0] }
    validateAbiTransform .strict cfg preIr midIr aw = true := by
  decide

-- 35. Reordered VS dropping Position provenance (substituting a constant for mid output 0) is rejected.
theorem buggy_abi_reordered_vs_position_dropped_rejected :
    let cfg : AbiInputConfig := { baseAbiCfgNoFlags with isVs := true, halfPixelFixup := false }
    let preIr : IrModule := { baseEmptyIr true with
      outputs := #[
        { id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 },
        { id := 1, ty := ⟨.float32, 4⟩, outFieldIdx := 1, semTag := 1, semIdx := 0 }
      ]
      outFieldCount := 2
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 1 2 3 4 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 5 6 7 8 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 0 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 1 1 }
      ] }
    let midIr : IrModule := { preIr with
      outputs := #[
        { id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 1, semIdx := 0 },
        { id := 1, ty := ⟨.float32, 4⟩, outFieldIdx := 1, semTag := 2, semIdx := 0 }
      ]
      outFieldCount := 2
      blocks := #[{ id := 0, insts := [0, 1, 4, 5, 6], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 1 2 3 4 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 5 6 7 8 },
        { result := 2, ty := ⟨.void, 0⟩, dead := true, payload := .storeOutput 0 0 },
        { result := 3, ty := ⟨.void, 0⟩, dead := true, payload := .storeOutput 1 1 },
        { result := 4, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0x3f800000 },
        { result := 5, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 4 },
        { result := 6, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 1 0 }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, some 1, some 2, some 3, none, none, none], midToPreBlock := #[some 0] }
    validateAbiTransform .strict cfg preIr midIr aw = false := by
  decide

-- 36. Reordered PS outputs (`Depth` before `Color0` in preIr, canonical `Color0` then `Depth` in midIr) preserve provenance.
theorem pos_abi_reordered_ps_depth_first_accepted :
    let cfg : AbiInputConfig := { baseAbiCfgNoFlags with isVs := false, writesDepth := true, colorOutputCount := 1 }
    let preIr : IrModule := { baseEmptyIr false with
      outputs := #[
        { id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0, semTag := 3, semIdx := 0 },
        { id := 1, ty := ⟨.float32, 4⟩, outFieldIdx := 1, semTag := 2, semIdx := 0 }
      ]
      outFieldCount := 2
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x3f000000 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 1 2 3 4 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 0 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 1 1 }
      ] }
    let midIr : IrModule := { preIr with
      outputs := #[
        { id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 },
        { id := 1, ty := ⟨.float32, 1⟩, outFieldIdx := 1, semTag := 3, semIdx := 0 }
      ]
      outFieldCount := 2
      blocks := #[{ id := 0, insts := [0, 1, 4, 5], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x3f000000 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 1 2 3 4 },
        { result := 2, ty := ⟨.void, 0⟩, dead := true, payload := .storeOutput 0 0 },
        { result := 3, ty := ⟨.void, 0⟩, dead := true, payload := .storeOutput 1 1 },
        { result := 4, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 },
        { result := 5, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 1 0 }
      ] }
    let aw : AbiWitness := { midToPreVal := #[some 0, some 1, some 2, some 3, none, none], midToPreBlock := #[some 0] }
    validateAbiTransform .strict cfg preIr midIr aw = true := by
  decide

-- 37. PP narrowing positive control: exact f16 const + hinted f16 add with boundary cast to f32 color output.
theorem pos_pp_narrow_hinted_add_accepted :
    let preIr : IrModule := { baseEmptyIr false with
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0x3f800000 0x3f000000 0 0x3f800000 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .add 0 0 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float16, 4⟩, dead := false, payload := .constFloat4 0x3f800000 0x3f000000 0 0x3f800000 },
        { result := 1, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .add 0 0 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .unaryOp .castF16ToF32 1 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 2 }
      ] }
    let w : PpWitness := {
      ppHints := #[false, true, false]
      narrowedPre := #[true, true, false]
      postToPreVal := #[some 0, some 1, none, some 2] }
    validatePpNarrow .fastMath preIr postIr w = true := by
  decide

-- 38. PP narrowing negative control: narrowing texture UV coordinate is rejected.
theorem buggy_pp_uv_coord_narrowed_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 4⟩, kindTag := 4, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      samplers := #[{ index := 0, texType := .twoD, isDepth := false, isShadow := false, isHalf := true, fusedTileSlot := none }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .sampleTex 0 .plain 0 none none none false false },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let postIr : IrModule := { preIr with
      insts := #[
        { result := 0, ty := ⟨.float16, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .sampleTex 0 .plain 0 none none none false false },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let w : PpWitness := {
      ppHints := #[true, false, false]
      narrowedPre := #[true, false, false]
      postToPreVal := #[some 0, some 1, some 2] }
    validatePpNarrow .fastMath preIr postIr w = false := by
  decide

-- 39. PP narrowing negative control: narrowing direct input to `rsq` is rejected.
theorem buggy_pp_rsq_input_narrowed_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0x3f800000 0x3f800000 0x3f800000 0x3f800000 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .unaryOp .rsq 0 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let postIr : IrModule := { preIr with
      insts := #[
        { result := 0, ty := ⟨.float16, 4⟩, dead := false, payload := .constFloat4 0x3f800000 0x3f800000 0x3f800000 0x3f800000 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .unaryOp .rsq 0 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let w : PpWitness := {
      ppHints := #[true, false, false]
      narrowedPre := #[true, false, false]
      postToPreVal := #[some 0, some 1, some 2] }
    validatePpNarrow .fastMath preIr postIr w = false := by
  decide

-- 40. PP narrowing negative control: narrowing an ALU op without `ppHint = true` is rejected.
theorem buggy_pp_unhinted_alu_narrowed_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0x3f800000 0x3f800000 0 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .add 0 0 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float16, 4⟩, dead := false, payload := .constFloat4 0x3f800000 0x3f800000 0 0 },
        { result := 1, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .add 0 0 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .unaryOp .castF16ToF32 1 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 2 }
      ] }
    let w : PpWitness := {
      ppHints := #[false, false, false]
      narrowedPre := #[true, true, false]
      postToPreVal := #[some 0, some 1, none, some 2] }
    validatePpNarrow .fastMath preIr postIr w = false := by
  decide

-- 41. PP narrowing negative control: narrowing a non-exact FP32 constant (`0.1f`) is rejected.
theorem buggy_pp_non_exact_f16_const_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x3dcccccd },
        { result := 1, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 0 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float16, 1⟩, dead := false, payload := .constFloat 0x3dcccccd },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .castF16ToF32 0 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let w : PpWitness := {
      ppHints := #[true, false]
      narrowedPre := #[true, false]
      postToPreVal := #[some 0, none, some 1] }
    validatePpNarrow .fastMath preIr postIr w = false := by
  decide

-- 42. PP narrowing negative control: narrowing `oDepth` (`semTag == 3`) producer is rejected.
theorem buggy_pp_depth_output_narrowed_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0, semTag := 3, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x3f000000 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .add 0 0 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float16, 1⟩, dead := false, payload := .constFloat 0x3f000000 },
        { result := 1, ty := ⟨.float16, 1⟩, dead := false, payload := .binaryOp .add 0 0 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .castF16ToF32 1 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 2 }
      ] }
    let w : PpWitness := {
      ppHints := #[true, true, false]
      narrowedPre := #[true, true, false]
      postToPreVal := #[some 0, some 1, none, some 2] }
    validatePpNarrow .fastMath preIr postIr w = false := by
  decide

-- 43. PP narrowing negative control: any narrowing in `strict` mode is rejected.
theorem buggy_pp_strict_mode_narrowing_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0x3f800000 0x3f000000 0 0x3f800000 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .add 0 0 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float16, 4⟩, dead := false, payload := .constFloat4 0x3f800000 0x3f000000 0 0x3f800000 },
        { result := 1, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .add 0 0 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .unaryOp .castF16ToF32 1 },
        { result := 3, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 2 }
      ] }
    let w : PpWitness := {
      ppHints := #[false, true, false]
      narrowedPre := #[true, true, false]
      postToPreVal := #[some 0, some 1, none, some 2] }
    validatePpNarrow .strict preIr postIr w = false := by
  simp [validatePpNarrow, validatePpNarrowWithReason,
        show (MathMode.strict == MathMode.strict) = true from rfl,
        Bind.bind, Except.bind, throw, throwThe, MonadExceptOf.throw]

-- 44. PP narrowing negative control: transitive backward SFU closure blocks
-- narrowing `mul` feeding `extractLane -> exp2` (multi-hop bypass closed).
theorem buggy_pp_exp2_arg_chain_narrowed_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false,
          payload := .constFloat4 0x3f000000 0x3f000000 0x3f000000 0x3f000000 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .mul 0 0 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .extractLane 1 0 },
        { result := 3, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .exp2 2 },
        { result := 4, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 3 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4, 5], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float16, 4⟩, dead := false,
          payload := .constFloat4 0x3f000000 0x3f000000 0x3f000000 0x3f000000 },
        { result := 1, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .mul 0 0 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .unaryOp .castF16ToF32 1 },
        { result := 3, ty := ⟨.float32, 1⟩, dead := false, payload := .extractLane 2 0 },
        { result := 4, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .exp2 3 },
        { result := 5, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 4 }
      ] }
    let w : PpWitness := {
      ppHints := #[false, true, false, false, false]
      narrowedPre := #[true, true, false, false, false]
      postToPreVal := #[some 0, some 1, none, some 2, some 3, some 4] }
    validatePpNarrow .fastMath preIr postIr w = false := by
  decide

-- 45. PP narrowing negative control: forward unbounded-magnitude closure blocks
-- narrowing `mul` consuming `rcp` without an intervening clamp barrier.
theorem buggy_pp_rcp_unbounded_consumer_narrowed_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 1⟩, kindTag := 0, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float32, 1⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .rcp 0 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x42c80000 },
        { result := 3, ty := ⟨.float32, 1⟩, dead := false, payload := .binaryOp .mul 1 2 },
        { result := 4, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 3 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4, 5, 6], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 1⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .rcp 0 },
        { result := 2, ty := ⟨.float16, 1⟩, dead := false, payload := .unaryOp .castF32ToF16 1 },
        { result := 3, ty := ⟨.float16, 1⟩, dead := false, payload := .constFloat 0x42c80000 },
        { result := 4, ty := ⟨.float16, 1⟩, dead := false, payload := .binaryOp .mul 2 3 },
        { result := 5, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .castF16ToF32 4 },
        { result := 6, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 5 }
      ] }
    let w : PpWitness := {
      ppHints := #[false, false, false, true, false]
      narrowedPre := #[false, false, true, true, false]
      postToPreVal := #[some 0, some 1, none, some 2, some 3, none, some 4] }
    validatePpNarrow .fastMath preIr postIr w = false := by
  decide

-- 46. PP narrowing positive control: redundant `castF32ToF16` on a narrowed
-- `_pp` value feeding a `float16` output may be elided directly.
theorem valid_pp_elided_cast_f32_to_f16_accepted :
    let preIr : IrModule := { baseEmptyIr false with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 4⟩, kindTag := 0, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float16, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .add 0 0 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .mul 1 0 },
        { result := 3, ty := ⟨.float16, 4⟩, dead := false, payload := .unaryOp .castF32ToF16 2 },
        { result := 4, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 3 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float16, 4⟩, dead := false, payload := .unaryOp .castF32ToF16 0 },
        { result := 2, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .add 1 1 },
        { result := 3, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .mul 2 1 },
        { result := 4, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 3 }
      ] }
    let w : PpWitness := {
      ppHints := #[false, true, true, false, false]
      narrowedPre := #[false, true, true, false, false]
      postToPreVal := #[some 0, none, some 1, some 2, some 4] }
    validatePpNarrow .fastMath preIr postIr w = true := by
  decide

-- 47. PP narrowing negative control: eliding `castF32ToF16` whose source was
-- NOT narrowed must be rejected.
theorem buggy_pp_elided_cast_non_narrowed_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 4⟩, kindTag := 0, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float16, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float16, 4⟩, dead := false, payload := .unaryOp .castF32ToF16 0 },
        { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 0 }
      ] }
    let w : PpWitness := {
      ppHints := #[false, false, false]
      narrowedPre := #[false, false, false]
      postToPreVal := #[some 0, some 2] }
    validatePpNarrow .fastMath preIr postIr w = false := by
  decide

-- 48. PP narrowing positive control: lane-aware backward hazard closure keeps
-- `.rgb` `_pp` cluster narrowable when only `.a` (via `writeMaskMerge(..., 0x8)`
-- -> `extractLane(_, 3)`) feeds `discard`.
theorem valid_pp_lane_aware_alpha_discard_accepted :
    let preIr : IrModule := { baseEmptyIr false with
      inputs := #[
        { id := 0, regIdx := 0, ty := ⟨.float32, 4⟩, kindTag := 0, d3dType := none },
        { id := 1, regIdx := 1, ty := ⟨.float32, 4⟩, kindTag := 0, d3dType := none }
      ]
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4, 5, 6, 7, 8, 9], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 1 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .add 0 0 },
        { result := 3, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .mul 2 0 },
        { result := 4, ty := ⟨.float32, 4⟩, dead := false, payload := .writeMaskMerge 3 1 8 },
        { result := 5, ty := ⟨.float32, 1⟩, dead := false, payload := .extractLane 4 3 },
        { result := 6, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x3f000000 },
        { result := 7, ty := ⟨.bool, 1⟩, dead := false, payload := .binaryOp .lt 5 6 },
        { result := 8, ty := ⟨.void, 0⟩, dead := false, payload := .discard (some 7) },
        { result := 9, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 4 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float16, 4⟩, dead := false, payload := .unaryOp .castF32ToF16 0 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 1 },
        { result := 3, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .add 1 1 },
        { result := 4, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .mul 3 1 },
        { result := 5, ty := ⟨.float32, 4⟩, dead := false, payload := .unaryOp .castF16ToF32 4 },
        { result := 6, ty := ⟨.float32, 4⟩, dead := false, payload := .writeMaskMerge 5 2 8 },
        { result := 7, ty := ⟨.float32, 1⟩, dead := false, payload := .extractLane 6 3 },
        { result := 8, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x3f000000 },
        { result := 9, ty := ⟨.bool, 1⟩, dead := false, payload := .binaryOp .lt 7 8 },
        { result := 10, ty := ⟨.void, 0⟩, dead := false, payload := .discard (some 9) },
        { result := 11, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 6 }
      ] }
    let w : PpWitness := {
      ppHints := #[false, false, true, true, false, false, false, false, false, false]
      narrowedPre := #[false, false, true, true, false, false, false, false, false, false]
      postToPreVal := #[some 0, none, some 1, some 2, some 3, none, some 4, some 5, some 6, some 7, some 8, some 9] }
    validatePpNarrow .fastMath preIr postIr w = true := by
  decide

-- 49. PP narrowing negative control: narrowing the `.a` producer feeding
-- `writeMaskMerge(..., 0x8)` -> `extractLane(_, 3)` -> `discard` must fail.
theorem buggy_pp_lane_aware_alpha_producer_narrowed_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      inputs := #[
        { id := 0, regIdx := 0, ty := ⟨.float32, 4⟩, kindTag := 0, d3dType := none },
        { id := 1, regIdx := 1, ty := ⟨.float32, 4⟩, kindTag := 0, d3dType := none }
      ]
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4, 5, 6, 7, 8], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 1 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .add 1 1 },
        { result := 3, ty := ⟨.float32, 4⟩, dead := false, payload := .writeMaskMerge 0 2 8 },
        { result := 4, ty := ⟨.float32, 1⟩, dead := false, payload := .extractLane 3 3 },
        { result := 5, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x3f000000 },
        { result := 6, ty := ⟨.bool, 1⟩, dead := false, payload := .binaryOp .lt 4 5 },
        { result := 7, ty := ⟨.void, 0⟩, dead := false, payload := .discard (some 6) },
        { result := 8, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 3 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 1 },
        { result := 2, ty := ⟨.float16, 4⟩, dead := false, payload := .unaryOp .castF32ToF16 1 },
        { result := 3, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .add 2 2 },
        { result := 4, ty := ⟨.float32, 4⟩, dead := false, payload := .unaryOp .castF16ToF32 3 },
        { result := 5, ty := ⟨.float32, 4⟩, dead := false, payload := .writeMaskMerge 0 4 8 },
        { result := 6, ty := ⟨.float32, 1⟩, dead := false, payload := .extractLane 5 3 },
        { result := 7, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat 0x3f000000 },
        { result := 8, ty := ⟨.bool, 1⟩, dead := false, payload := .binaryOp .lt 6 7 },
        { result := 9, ty := ⟨.void, 0⟩, dead := false, payload := .discard (some 8) },
        { result := 10, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 5 }
      ] }
    let w : PpWitness := {
      ppHints := #[false, false, true, false, false, false, false, false, false]
      narrowedPre := #[false, false, true, false, false, false, false, false, false]
      postToPreVal := #[some 0, some 1, none, some 2, none, some 3, some 4, some 5, some 6, some 7, some 8] }
    validatePpNarrow .fastMath preIr postIr w = false := by
  decide

-- 50. PP narrowing positive control: shared exact-f16 constant cloned as a
-- zero-cost `float16` literal while keeping the original `float32` constant live.
theorem valid_pp_cloned_exact_f16_const_accepted :
    let preIr : IrModule := { baseEmptyIr false with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 4⟩, kindTag := 0, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4, 5], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false,
          payload := .constFloat4 0x3f000000 0x3f000000 0x3f000000 0x3f000000 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .add 0 1 },
        { result := 3, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .mul 2 1 },
        { result := 4, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .add 3 1 },
        { result := 5, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 4 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4, 5, 6, 7, 8], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float16, 4⟩, dead := false, payload := .unaryOp .castF32ToF16 0 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false,
          payload := .constFloat4 0x3f000000 0x3f000000 0x3f000000 0x3f000000 },
        { result := 3, ty := ⟨.float16, 4⟩, dead := false,
          payload := .constFloat4 0x3f000000 0x3f000000 0x3f000000 0x3f000000 },
        { result := 4, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .add 1 3 },
        { result := 5, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .mul 4 3 },
        { result := 6, ty := ⟨.float32, 4⟩, dead := false, payload := .unaryOp .castF16ToF32 5 },
        { result := 7, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .add 6 2 },
        { result := 8, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 7 }
      ] }
    let w : PpWitness := {
      ppHints := #[false, false, true, true, false, false]
      narrowedPre := #[false, false, true, true, false, false]
      postToPreVal := #[some 0, none, some 1, none, some 2, some 3, none, some 4, some 5] }
    validatePpNarrow .fastMath preIr postIr w = true := by
  decide

-- 51. PP narrowing negative control: cloning an inexact float32 constant
-- (`1/3`) as a `float16` literal must be rejected.
theorem buggy_pp_cloned_inexact_f16_const_rejected :
    let preIr : IrModule := { baseEmptyIr false with
      inputs := #[{ id := 0, regIdx := 0, ty := ⟨.float32, 4⟩, kindTag := 0, d3dType := none }]
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0, semTag := 2, semIdx := 0 }]
      outFieldCount := 1
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float32, 4⟩, dead := false,
          payload := .constFloat4 0x3eaaaaab 0x3eaaaaab 0x3eaaaaab 0x3eaaaaab },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .add 0 1 },
        { result := 3, ty := ⟨.float32, 4⟩, dead := false, payload := .binaryOp .mul 2 1 },
        { result := 4, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 3 }
      ] }
    let postIr : IrModule := { preIr with
      blocks := #[{ id := 0, insts := [0, 1, 2, 3, 4, 5, 6, 7], term := .ret }]
      insts := #[
        { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .loadInput 0 },
        { result := 1, ty := ⟨.float16, 4⟩, dead := false, payload := .unaryOp .castF32ToF16 0 },
        { result := 2, ty := ⟨.float32, 4⟩, dead := false,
          payload := .constFloat4 0x3eaaaaab 0x3eaaaaab 0x3eaaaaab 0x3eaaaaab },
        { result := 3, ty := ⟨.float16, 4⟩, dead := false,
          payload := .constFloat4 0x3eaaaaab 0x3eaaaaab 0x3eaaaaab 0x3eaaaaab },
        { result := 4, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .add 1 3 },
        { result := 5, ty := ⟨.float16, 4⟩, dead := false, payload := .binaryOp .mul 4 3 },
        { result := 6, ty := ⟨.float32, 4⟩, dead := false, payload := .unaryOp .castF16ToF32 5 },
        { result := 7, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 6 }
      ] }
    let w : PpWitness := {
      ppHints := #[false, false, true, true, false]
      narrowedPre := #[false, false, true, true, false]
      postToPreVal := #[some 0, none, some 1, none, some 2, some 3, none, some 4] }
    validatePpNarrow .fastMath preIr postIr w = false := by
  decide

end Dxmt9MslValidator
