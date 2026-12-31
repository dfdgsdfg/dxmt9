import Dxmt9MslValidator

/-!
# Pinned Headline Theorem Signatures for `Dxmt9MslValidator` (`R-VERIF-17.4`)
-/

open Dxmt9AirValidator
open Dxmt9MslValidator

-- ── SSA Optimizer Validation ────────────────────────────────────────────────

example : ∀ (mm : MathMode) (preIr postIr : IrModule) (w : OptWitness),
    validateIrOpt mm preIr postIr w = true ↔ validateIrOptWithReason mm preIr postIr w = .ok () :=
  Dxmt9MslValidator.validateIrOpt_ok_iff

example : ∀ (mm : MathMode) (preIr postIr : IrModule) (w : OptWitness),
    validateIrOpt mm preIr postIr w = true →
    irDeclsMatch preIr postIr = true ∧
    (checkIrSsaWellFormed "pre" preIr).isOk = true ∧
    (checkIrSsaWellFormed "post" postIr).isOk = true ∧
    checkDomTable preIr w.domPre = true ∧
    checkDemandedClosure postIr w.demandedPost = true ∧
    w.postToPreBlock.getD 0 1 = 0 ∧
    validateIrOptWithReason mm preIr postIr w = .ok () :=
  Dxmt9MslValidator.validateIrOpt_checks_hold

example : ∀ (O : ExtOracle) (mm : MathMode) (postIr : IrModule) (env : RuntimeEnv)
    (fuel : Nat) (obs1 obs2 : FinalObs),
    evalIr O mm postIr env fuel = .done obs1 →
    evalIr O mm postIr env fuel = .done obs2 →
    obs1 = obs2 :=
  Dxmt9MslValidator.validateIrOpt_postIr_deterministic

-- ── Runtime ABI Contract & Transform Validation ─────────────────────────────

example : ∀ (cfg : AbiInputConfig) (midIr : IrModule) (abi : AbiContractSummary),
    validateAbiContract cfg midIr abi = true →
    (abi.halfSampleSafeMask &&& abi.sampledDepthUsedMask) = 0 ∧
    (abi.halfSampleSafeMask &&& abi.shadowCompareUsedMask) = 0 ∧
    (abi.halfSampleSafeMask &&& abi.fetch4SamplerMask) = 0 ∧
    (abi.halfSampleSafeMask &&& fusedTileMaskOf cfg.fusedTilePairs) = 0 :=
  Dxmt9MslValidator.abiContract_halfSample_disjoint_sound

example : ∀ (cfg : AbiInputConfig) (midIr : IrModule) (abi : AbiContractSummary),
    validateAbiContract cfg midIr abi = true →
    (∀ inst ∈ midIr.insts.toList, checkAbiInstCoverage midIr abi inst = true) ∧
    (abi.shadowCompareUsedMask &&& abi.sampledDepthUsedMask) = abi.shadowCompareUsedMask :=
  Dxmt9MslValidator.abiContract_resource_coverage_sound

example : ∀ (mm : MathMode) (cfg : AbiInputConfig) (preIr midIr : IrModule) (aw : AbiWitness),
    validateAbiTransform mm cfg preIr midIr aw = true →
    checkAbiSamplePrecedence cfg midIr = true ∧
    checkPsAlphaTestOrdering cfg midIr = true ∧
    checkPsHalfColorOutputs cfg midIr = true ∧
    checkVsReturnEpilogue cfg midIr = true ∧
    checkPsReturnEpilogue cfg midIr = true :=
  Dxmt9MslValidator.validateAbiTransform_checks_hold

example : ∀ (mm : MathMode) (cfg : AbiInputConfig) (preIr midIr postIr : IrModule)
    (abi : AbiContractSummary) (aw : AbiWitness) (ow : OptWitness),
    validateRuntimeAbi mm cfg preIr midIr postIr abi aw ow = true →
    validateAbiContract cfg postIr abi = true ∧
    validateAbiTransform mm cfg preIr midIr aw = true ∧
    validateIrOpt mm midIr postIr ow = true :=
  Dxmt9MslValidator.validateRuntimeAbi_checks_hold

-- ── MSL ABI Slot Disjointness & Binding Coverage ────────────────────────────

example : allVsBufferSlots.Nodup ∧ allVsBufferSlots.all (· < 30) = true :=
  Dxmt9MslValidator.vsBufferSlots_pairwise_disjoint

example : allPsBufferSlots.Nodup ∧ allPsBufferSlots.all (· < 13) = true :=
  Dxmt9MslValidator.psBufferSlots_pairwise_disjoint

example : ∀ (ir : IrModule) (decl : MslAbiDecl),
    validateMslBindings ir decl = true →
    ir.isVs = decl.isVs ∧
    (decl.params.toList.filterMap fun | .buf _ _ s => some s | _ => none).Nodup ∧
    (decl.params.toList.filterMap fun | .tex s _ _ _ _ => some s | _ => none).Nodup ∧
    (decl.params.toList.filterMap fun | .smp s => some s | _ => none).Nodup ∧
    (decl.params.toList.filterMap fun | .tile _ slot => some slot | _ => none).Nodup ∧
    (decl.params.toList.filterMap fun | .fc id => some id | _ => none).Nodup ∧
    (∀ p ∈ decl.params.toList, match p with
      | .buf role idx slot => canonicalBufferSlot decl.isVs role idx = some slot
      | .tex s isD isSh isH _ => !(isH && isD) && !(isH && isSh) && s < 16
      | .smp s => s < 16
      | .tile s slot => s < 16 && slot < 8
      | .fc _ => decl.useFunctionConstants = true) ∧
    (∀ inst ∈ ir.insts.toList, checkInstBindingCoverage ir decl inst = true) :=
  Dxmt9MslValidator.validateMslBindings_sound

-- ── MSL Semantics & End-to-End IR-to-MSL Validator Soundness ────────────────

example : ∀ (O : ExtOracle) (mm : MathMode) (ir : IrModule) (prog : MslProgram)
    (env : RuntimeEnv) (fuel fuel' : Nat) (obs : FinalObs),
    fuel ≤ fuel' →
    evalMslProgram O mm ir prog env fuel = .done obs →
    evalMslProgram O mm ir prog env fuel' = .done obs :=
  Dxmt9MslValidator.evalMslProgram_fuel_mono

example : ∀ (O : ExtOracle) (mm : MathMode) (ir : IrModule) (prog : MslProgram)
    (env : RuntimeEnv) (fuel : Nat) (obs1 obs2 : FinalObs),
    evalMslProgram O mm ir prog env fuel = .done obs1 →
    evalMslProgram O mm ir prog env fuel = .done obs2 →
    obs1 = obs2 :=
  Dxmt9MslValidator.evalMslProgram_deterministic

example : ∀ (mm : MathMode) (ir : IrModule) (prog : MslProgram),
    validateIrToMsl mm ir prog = true ↔ validateIrToMslWithReason mm ir prog = .ok () :=
  Dxmt9MslValidator.validateIrToMsl_ok_iff

example : ∀ (mm : MathMode) (ir : IrModule) (prog : MslProgram),
    validateIrToMsl mm ir prog = true →
    validateMslBindings ir prog.abi = true ∧
    checkEntryNoPhi ir = true ∧
    validateIrToMslWithReason mm ir prog = .ok () :=
  Dxmt9MslValidator.validateIrToMsl_bindings_sound

example : ∀ (O : ExtOracle), LawfulMslOracle O →
    ∀ (mm : MathMode) (ir : IrModule) (vlk : Nat → Nat → Nat) (decl : MslAbiDecl)
    (env : RuntimeEnv) (irSt : IrExecState) (mslSt : MslExecState) (sc : MslScope)
    (inst : IrInst) (expr : MslExpr),
    MslStateRel O ir vlk irSt mslSt sc →
    (mslExprReads expr).all sc.inScope = true →
    checkMslExpr mm ir vlk decl inst expr = true →
    (∀ (target : UInt32) rhs b, inst.payload = .binaryOp .pow b rhs →
      isConstFloatAllBits ir rhs (fun k => k == target) = true →
      ∀ l, (irSt.vals rhs).getD l .vUndef = .vF32 target) →
    (∀ rhs b, inst.payload = .binaryOp .pow b rhs →
      isConstFloatAllBits ir rhs (fun k => k != bitsZeroF32 && k != bitsNegZeroF32 && !isNaNBits k) = true →
      ∀ l, ∃ k, (irSt.vals rhs).getD l .vUndef = .vF32 k ∧
                k ≠ bitsZeroF32 ∧ k ≠ bitsNegZeroF32 ∧ isNaNBits k = false) →
    (∀ src, inst.payload = .unaryOp .rcp src → (irSt.vals src).length = inst.ty.lanes) →
    (evalIrInstNonPhi O mm ir.toCfg (fun j => ir.insts[j]?.map (·.ty)) env irSt inst).vals inst.result =
      evalMslExpr O mm ir.toCfg env mslSt inst.ty expr ∨
    (∃ sid idx val m, inst.payload = .storeScratch sid idx val m) ∨
    (∃ c, inst.payload = .discard c) ∨
    (∃ oid vid, inst.payload = .storeOutput oid vid) ∨
    (∃ inc, inst.payload = .phi inc) :=
  Dxmt9MslValidator.checkMslExpr_vals_agree

example : ∀ (O : ExtOracle), LawfulMslOracle O →
    ∀ (mm : MathMode) (ir : IrModule) (prog : MslProgram) (env : RuntimeEnv)
    (fuel : Nat) (obs : FinalObs),
    validateIrToMsl mm ir prog = true →
    evalMslProgram O mm ir prog env fuel = .done obs →
    validateMslBindings ir prog.abi = true ∧
    checkEntryNoPhi ir = true ∧
    (∃ st fl, evalMslStmts O mm ir.toCfg env false fuel (initMslState ir prog) prog.body = .ok st fl ∧
      obs = { outputs := finalizeIrOutputs ir st.outputs, discarded := st.discarded }) ∧
    (∀ fuel', fuel ≤ fuel' → evalMslProgram O mm ir prog env fuel' = .done obs) :=
  Dxmt9MslValidator.validateIrToMsl_sound

example : ∀ (O : ExtOracle) (mm : MathMode) (ir : IrModule) (prog : MslProgram)
    (env : RuntimeEnv) (fuel : Nat) (obs1 obs2 : FinalObs),
    validateIrToMsl mm ir prog = true →
    evalMslProgram O mm ir prog env fuel = .done obs1 →
    evalMslProgram O mm ir prog env fuel = .done obs2 →
    obs1 = obs2 :=
  Dxmt9MslValidator.validateIrToMsl_obs_unique

-- ── Conditional-Block Split & Selective FP16 Precision Narrowing ────────────

example : ∀ (O : ExtOracle) (mm : MathMode) (m m' : IrModule) (condBb thenBb cutPos : Nat)
    (env : RuntimeEnv) (fuel : Nat) (obs : FinalObs),
    splitOneCondBlock m condBb thenBb cutPos = some m' →
    evalIr O mm m env fuel = .done obs →
    evalIr O mm m' env (2 * fuel + 1) = .done obs :=
  Dxmt9MslValidator.splitOneCondBlock_refines_evalIr

example : ∀ (O : ExtOracle) (mm : MathMode) (pre post : IrModule)
    (steps : List (Nat × Nat × Nat)),
    checkSplitCondSteps pre post steps = true →
    ∀ (env : RuntimeEnv) (fuel : Nat) (obs : FinalObs),
    evalIr O mm pre env fuel = .done obs →
    ∃ fuel', evalIr O mm post env fuel' = .done obs :=
  Dxmt9MslValidator.checkSplitCondSteps_sound

example : ∀ (mode : MathMode) (preIr postIr : IrModule) (w : PpWitness),
    validatePpNarrowWithReason mode preIr postIr w = .ok () →
    checkIrTypeWf preIr = true ∧
    checkIrTypeWf postIr = true ∧
    irDeclsMatch preIr postIr = true ∧
    (mode = .strict → (∀ (i : Nat), w.narrowedPre[i]? ≠ some true) ∧ (preIr == postIr) = true) ∧
    (∀ (i : Nat), w.narrowedPre[i]? = some true →
      (computePpHazardMask preIr).getD i false = false ∧
      checkPreInstNarrowAllowed preIr (computePpHazardMask preIr) w i = true) ∧
    (∀ (j : Nat) (inst : IrInst), postIr.insts[j]? = some inst → inst.dead = false →
      match w.postToPreVal[j]? with
      | some (some p) =>
        ∃ preInst, preIr.insts[p]? = some preInst ∧ preInst.dead = false ∧
          isElidedPreCast preIr w p = false ∧
          inst.ty.lanes = preInst.ty.lanes ∧
          inst.ty.scalar = (if w.narrowedPre.getD p false then .float16 else preInst.ty.scalar) ∧
          ppPayloadShapeMatches preIr w postIr preInst.payload inst.payload = true
      | some none =>
        (∃ src, isPpBoundaryCast inst.payload = some src ∧
          ∃ p, w.postToPreVal[src]? = some (some p)) ∨
        isExactF16ConstInst inst = true
      | none => False) :=
  Dxmt9MslValidator.validatePpNarrow_sound
