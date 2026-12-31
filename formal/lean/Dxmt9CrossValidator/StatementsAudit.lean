import Dxmt9CrossValidator

/-!
# Pinned Headline Theorem Signatures for `Dxmt9CrossValidator` (`R-VERIF-17.4`)
-/

open Dxmt9AirValidator
open Dxmt9MslValidator
open Dxmt9D3dbcValidator
open Dxmt9TbdrValidator
open Dxmt9CrossValidator

-- ── Fused Tile-Input Equivalence ────────────────────────────────────────────

example : ∀ (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (outScalar : ScalarType) (sid : Nat) (kind : SampleKind)
    (cVal : VecVal) (bVal dxVal dyVal : Option VecVal) (proj flip2D : Bool),
    irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers = true →
    TileSample1To1Contract O env fusedPairs →
    (∀ sdS sdF, sIr.samplers[sid]? = some sdS → fIr.samplers[sid]? = some sdF →
      sdS.fusedTileSlot ≠ sdF.fusedTileSlot → kind ≠ .fetch4 ∧ outScalar ≠ .float16) →
    evalIrSampleVal O mm sIr.toCfg env outScalar sid kind cVal bVal dxVal dyVal proj flip2D =
    evalIrSampleVal O mm fIr.toCfg env outScalar sid kind cVal bVal dxVal dyVal proj flip2D :=
  Dxmt9CrossValidator.evalIrSampleVal_fused_tile_equiv

example : ∀ (O : ExtOracle) (mm : MathMode)
    (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (env : RuntimeEnv) (fuel : Nat),
    irFusedReplacementValid sIr fIr fusedPairs = true →
    TileSample1To1Contract O env fusedPairs →
    evalIr O mm sIr env fuel = evalIr O mm fIr env fuel :=
  Dxmt9CrossValidator.evalIr_fused_tile_equiv

-- ── Discard & External Sampler Soundness ────────────────────────────────────

example : ∀ (O : ExtOracle) (mm : MathMode)
    (m : IrModule) (env : RuntimeEnv) (fuel : Nat) (obs : FinalObs),
    irMayDiscard m = false →
    evalIr O mm m env fuel = .done obs →
    obs.discarded = false :=
  Dxmt9CrossValidator.irMayDiscard_false_no_discard

example : ∀ (O : ExtOracle), LawfulOracle O →
    ∀ (mm : MathMode) (env : RuntimeEnv) (preIr expIr : IrModule) (air : AirModule)
    (w : TranslationWitness),
    envWellTyped O expIr.toCfg env →
    (∀ iid info, expIr.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes) →
    (∀ iid kt lanes dt, AirParamRole.input iid kt lanes dt ∈ air.params.toList →
      (env.inputVal iid).length = lanes) →
    validateIrToAir mm preIr expIr air w = true →
    irMayDiscard preIr = false →
    ∀ (fuelIr fuelAir : Nat) (obsIr obsAir : FinalObs),
    evalIr O mm preIr env fuelIr = .done obsIr →
    evalAir O mm air env fuelAir = .done obsAir →
    obsAir.discarded = false :=
  Dxmt9CrossValidator.air_no_discard_of_irMayDiscard_false

example : ∀ (m : IrModule) (inst : IrInst) (sd : IrSamplerInfo)
    (sid : Nat) (kind : SampleKind) (coord : Nat)
    (b dx dy : Option Nat) (proj flip2D : Bool) (claimedMask : Nat)
    (allowPs1Proj : Bool) (bumpDelta : Option Nat),
    (irLiveExternalSamplerMask m &&& claimedMask) = irLiveExternalSamplerMask m →
    inst ∈ m.insts.toList →
    inst.dead = false →
    inst.payload = .sampleTex sid kind coord b dx dy proj flip2D allowPs1Proj bumpDelta →
    m.samplers[sid]? = some sd →
    sd.fusedTileSlot = none →
    (irSamplerBit m.isVs sd.index &&& claimedMask) = irSamplerBit m.isVs sd.index :=
  @Dxmt9CrossValidator.irLiveExternalSamplerMask_sound

-- ── Cross-Bundle Master & 5-Stage End-to-End Composition Soundness ──────────

example : ∀ (b : CrossBundle),
    validateCrossBundle b = true ↔ validateCrossBundleWithReason b = .ok () :=
  Dxmt9CrossValidator.validateCrossBundle_ok_iff

example : ∀ (b : CrossBundle),
    validateCrossBundle b = true →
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
    (∀ lt, b.loweringTrace = some lt → ∃ oid, b.drawOpId = some oid) :=
  Dxmt9CrossValidator.validateCrossBundle_checks_hold

example : ∀ {α : Type}
    (O : ExtOracle), LawfulOracle O →
    ∀ (alg : GpuAlgebra α)
    (b : CrossBundle) (sIr : IrModule) (at' : ParsedTrace) (lt : LoweringTrace)
    (env : RuntimeEnv) (m0 : Mem α) (fuelIr : Nat) (obsIr : FinalObs),
    validateCrossBundle b = true →
    b.serialIr = some sIr →
    b.airTrace = some at' →
    b.loweringTrace = some lt →
    TileSample1To1Contract O env b.usageClaim.fusedTilePairs →
    envWellTyped O at'.expIr.toCfg env →
    (∀ iid info, at'.expIr.toCfg.inputs[iid]? = some info →
      (env.inputVal iid).length = info.ty.lanes) →
    (∀ iid kt lanes dt,
      AirParamRole.input iid kt lanes dt ∈ at'.air.params.toList →
      (env.inputVal iid).length = lanes) →
    (∀ t a s, m0 t a s = evalSymVal alg (symInitMem lt.initUndef t a s)) →
    evalIr O at'.mode sIr env fuelIr = .done obsIr →
    (∃ oid, b.drawOpId = some oid) ∧
    (∃ fuelAir, evalAir O at'.mode at'.air env fuelAir = .done obsIr) ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).fault = none ∧
    (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).obs =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).obs ∧
    (∀ t a s, (t, a, s) ∈ lt.liveOut →
      (evalMetal4With alg (collectTraceSubs lt) lt.metal4Ops m0 lt.initMemoryless).dramMem t a s =
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).mem t a s) :=
  @Dxmt9CrossValidator.shader_air_tbdr_fused_sound

example : ∀ {α : Type}
    (O : ExtOracle), LawfulMslOracle O →
    ∀ (alg : GpuAlgebra α)
    (b : CrossBundle) (sIr : IrModule) (abt : ParsedAbiTrace) (mt : ParsedMslTrace)
    (lt : LoweringTrace) (env : RuntimeEnv) (m0 : Mem α)
    (fuelIr fuelMsl : Nat) (obsIr obsMsl : FinalObs),
    validateCrossBundle b = true →
    b.serialIr = some sIr →
    b.abiTrace = some abt →
    b.mslTrace = some mt →
    b.loweringTrace = some lt →
    TileSample1To1Contract O env b.usageClaim.fusedTilePairs →
    (∀ t a s, m0 t a s = evalSymVal alg (symInitMem lt.initUndef t a s)) →
    evalIr O mt.mode sIr env fuelIr = .done obsIr →
    evalMslProgram O mt.mode mt.ir mt.prog env fuelMsl = .done obsMsl →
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
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).mem t a s) :=
  @Dxmt9CrossValidator.shader_msl_tbdr_fused_sound

example : ∀ {α : Type}
    (O : ExtOracle), LawfulOracle O → LawfulMslOracle O →
    ∀ (alg : GpuAlgebra α)
    (b : CrossBundle) (dt : LowerTrace) (sIr : IrModule)
    (abt : ParsedAbiTrace) (at' : ParsedTrace) (mt : ParsedMslTrace) (lt : LoweringTrace)
    (env : RuntimeEnv) (m0 : Mem α) (fuelIr fuelMsl : Nat) (obsIr obsMsl : FinalObs),
    validateCrossBundle b = true →
    b.d3dbcTrace = some dt →
    b.serialIr = some sIr →
    b.abiTrace = some abt →
    b.airTrace = some at' →
    b.mslTrace = some mt →
    b.loweringTrace = some lt →
    TileSample1To1Contract O env b.usageClaim.fusedTilePairs →
    envWellTyped O at'.expIr.toCfg env →
    (∀ iid info, at'.expIr.toCfg.inputs[iid]? = some info →
      (env.inputVal iid).length = info.ty.lanes) →
    (∀ iid kt lanes dt',
      AirParamRole.input iid kt lanes dt' ∈ at'.air.params.toList →
      (env.inputVal iid).length = lanes) →
    (∀ t a s, m0 t a s = evalSymVal alg (symInitMem lt.initUndef t a s)) →
    evalIr O at'.mode sIr env fuelIr = .done obsIr →
    evalIr O mt.mode sIr env fuelIr = .done obsIr →
    evalMslProgram O mt.mode mt.ir mt.prog env fuelMsl = .done obsMsl →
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
      (evalD3d9With alg (collectTraceSubs lt) lt.d3d9Ops m0).mem t a s) :=
  @Dxmt9CrossValidator.shader_d3dbc_air_msl_tbdr_end_to_end_sound

-- ── Required Negative Control ───────────────────────────────────────────────

example :
    let insts : Array IrInst := #[
      { result := 0, ty := ⟨.float32, 4⟩, dead := false, payload := .constFloat4 0 0 0 0 },
      { result := 1, ty := ⟨.float32, 4⟩, dead := false,
        payload := .sampleTex 0 .plain 0 none none none false false },
      { result := 2, ty := ⟨.void, 0⟩, dead := false, payload := .storeOutput 0 1 }
    ]
    let m : IrModule := {
      isVs := false, major := 2, minor := 0,
      inputs := #[],
      outputs := #[{ id := 0, ty := ⟨.float32, 4⟩, outFieldIdx := 0 }],
      samplers := #[{ index := 0, texType := .twoD, isDepth := false, isShadow := false,
                      isHalf := false, fusedTileSlot := none }],
      scratchCounts := #[], defFloats := [],
      blocks := #[{ id := 0, insts := List.range insts.size, term := .ret }],
      insts,
      extraVsPosField := none, extraFsColorField := none, outFieldCount := 1,
      maxConstIdx := 0, hasRuntimeConstWrites := false, useDirectBanks := false,
      useCompactInt := false, isRawBufferPull := false,
      vertexDefaultStride := 0, vertexStreamStrides := #[]
    }
    let tc : TbdrDrawCrossContext := {
      colorWriteMask := 1, fullOverColorMask := 0, fullOverDepth := false,
      physColorCount := 2,
      logToPhys := [1, 255, 255, 255, 0, 255, 255, 255],
      tileReadPhys := [0],
      boundSampledTexMask := 1, extSampledMask := 0, hasDepthOrStencil := false
    }
    let air : AirModule := {
      isVs := false, numGlobals := 0, numFunctions := 1, globals := #[], constants := #[],
      params := #[.texture 0 false false false .twoD], outFieldCount := 1, blocks := #[]
    }
    let w : TranslationWitness := {
      irToEmitBb := #[], valMap := #[], narrowMask := #[],
      scratchAllocaIds := #[], rawStreamBaseIds := #[], fetch4OfsIds := #[]
    }
    let b : CrossBundle := {
      usageClaim := { isVs := false, samplerMask := 1 }
      tbdrCtx := tc
      airTrace := some { mode := .strict, preIr := m, expIr := m, air, witness := w }
      requiredSections := ["AIR_TRACE", "D3DBC"]
    }
    validateCrossBundle b = false ∧
    (match validateCrossBundleWithReason b with
     | .error msg => msg == "cross: missing required section 'D3DBC'"
     | .ok () => false) = true :=
  Dxmt9CrossValidator.nc_cross_rejects_missing_required_section
