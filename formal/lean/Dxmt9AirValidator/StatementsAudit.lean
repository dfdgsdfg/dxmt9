import Dxmt9AirValidator

/-!
# Pinned Headline Theorem Signatures for `Dxmt9AirValidator` (`R-VERIF-17.4`)
-/

open Dxmt9AirValidator

-- ── Core IR / AIR Determinism ───────────────────────────────────────────────

example : ∀ (O : ExtOracle) (mm : MathMode) (m : IrModule) (env : RuntimeEnv)
    (fuel : Nat) (obs1 obs2 : FinalObs),
    evalIr O mm m env fuel = .done obs1 →
    evalIr O mm m env fuel = .done obs2 →
    obs1 = obs2 :=
  Dxmt9AirValidator.evalIr_deterministic

example : ∀ (O : ExtOracle) (mm : MathMode) (air : AirModule) (env : RuntimeEnv)
    (fuel : Nat) (obs1 obs2 : FinalObs),
    evalAir O mm air env fuel = .done obs1 →
    evalAir O mm air env fuel = .done obs2 →
    obs1 = obs2 :=
  Dxmt9AirValidator.evalAir_deterministic

-- ── Lane Narrowing & Conditional-Discard Expansion ──────────────────────────

example : ∀ {α : Type} (m : Fin 16) (v : List α),
    v.length = 4 →
    ∀ (k : Fin 4), maskBit m k = true →
    (packLanes m.val v)[compactLaneIndex m.val k.val]? = v[k.val]? :=
  @Dxmt9AirValidator.packLanes_get_compact

example : ∀ (srcMask outMask : Fin 16) (lanes : Fin 4 → Fin 4),
    (∀ c : Fin 4, maskBit outMask c = true → maskBit srcMask (lanes c) = true) →
    ∀ (v : VecVal), v.length = 4 →
    ((List.range 4).filter (fun c => maskBitNat outMask.val c)).filterMap
      (fun c => (packLanes srcMask.val v)[compactLaneIndex srcMask.val (lanes (Fin.ofNat 4 c)).val]?) =
    packLanes outMask.val
      ((List.range 4).map fun c => v.getD (lanes (Fin.ofNat 4 c)).val .vUndef) :=
  Dxmt9AirValidator.narrow_swizzle_sound

example : ∀ (O : ExtOracle) (mm : MathMode)
    (m : IrModule) (b pos instIdx : Nat) (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (env : RuntimeEnv) (fuel : Nat) (obs : FinalObs),
    0 < m.blocks.size →
    m.blocks[b]? = some bb →
    bb.insts[pos]? = some instIdx →
    m.insts[instIdx]? = some inst →
    inst.dead = false →
    inst.payload = .discard (some cond) →
    wfForExpand m →
    instIdxUniqueAt m instIdx →
    (b = 0 → ∀ k ∈ bb.insts.take pos,
      match m.insts[k]? with
      | some ik => match ik.payload with | .phi _ => False | _ => True
      | none => True) →
    evalIr O mm m env fuel = .done obs →
    ∃ fuel', evalIr O mm (expandOneCondDiscard m b pos) env fuel' = .done obs :=
  Dxmt9AirValidator.expandOneCondDiscard_refines_evalIr

example : ∀ (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (pre post : IrModule) (fuel : Nat) (obs : FinalObs),
    checkWfAllExpand pre = true →
    checkExpandDiscards pre post = true →
    evalIr O mm pre env fuel = .done obs →
    ∃ fuel', evalIr O mm post env fuel' = .done obs :=
  Dxmt9AirValidator.checkExpandDiscards_sound

-- ── Symbolic Execution Soundness ────────────────────────────────────────────

example : ∀ (O : ExtOracle), LawfulOracle O →
    ∀ (mm : MathMode) (env : RuntimeEnv) (m : IrModule)
    (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal),
    checkIrTypeWf m = true →
    envWellTyped O m.toCfg env →
    (∀ iid info, m.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes) →
    ∀ (prevBb instIdx : Nat) (symSt : SymIrState) (irSt : IrExecState),
    irStateSim O mm env m irE sc0 symSt irSt →
    (symExecIrInst mm m symSt instIdx).ok = true →
    irStateSim O mm env m irE sc0 (symExecIrInst mm m symSt instIdx)
      (evalIrInst O mm m env prevBb irSt instIdx) :=
  Dxmt9AirValidator.symExecIrInst_sound

example : ∀ (O : ExtOracle), LawfulOracle O →
    ∀ (mm : MathMode) (env : RuntimeEnv) (m : IrModule)
    (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal),
    checkIrTypeWf m = true →
    envWellTyped O m.toCfg env →
    (∀ iid info, m.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes) →
    ∀ (prevBb : Nat) (irSeed : List (Nat × SymV)) (irSt0 : IrExecState)
    (insts : List Nat),
    irStateSim O mm env m irE sc0 (initSymIrState irSeed) irSt0 →
    (symExecIrBlock mm m irSeed insts).ok = true →
    irStateSim O mm env m irE sc0 (symExecIrBlock mm m irSeed insts)
      (evalIrBlock O mm m env prevBb irSt0 insts) :=
  Dxmt9AirValidator.symExecIrBlock_sound

example : ∀ (O : ExtOracle), LawfulOracle O →
    ∀ (mm : MathMode) (env : RuntimeEnv) (cfg : IrModuleCfg)
    (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (isVs isEntryBlock : Bool) (maxConstIdx : Nat)
    (vlk : Nat → Nat → Nat) (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType),
    envWellTyped O cfg env →
    (∀ iid t, inTy iid = some t → ∃ info, cfg.inputs[iid]? = some info ∧ t = irInputInfoScalar cfg.isVs info) →
    (∀ id lane, match varTy id with | some t => svalHasScalar t ((irE id).getD lane .vUndef) | none => True) →
    (∀ sid idx lane, svalHasScalar .float32 ((sc0 sid idx).getD lane .vUndef)) →
    (isEntryBlock = true → ∀ sid idx, sc0 sid idx = [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32]) →
    vlkSound O irE vlk →
    ∀ (prevEmitBb : Nat) (symSt : SymAirState) (airSt : AirExecState) (inst : AirInst),
    symSt.term = .missing →
    airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy symSt (.cont airSt) →
    (symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy symSt inst).ok = true →
    airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy
      (symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy symSt inst)
      (evalAirInst O mm isVs env prevEmitBb airSt inst) :=
  Dxmt9AirValidator.symExecAirInst_sound

example : ∀ (O : ExtOracle), LawfulOracle O →
    ∀ (mm : MathMode) (env : RuntimeEnv) (cfg : IrModuleCfg)
    (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (isVs isEntryBlock : Bool) (maxConstIdx : Nat)
    (vlk : Nat → Nat → Nat) (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType),
    envWellTyped O cfg env →
    (∀ iid t, inTy iid = some t → ∃ info, cfg.inputs[iid]? = some info ∧ t = irInputInfoScalar cfg.isVs info) →
    (∀ id lane, match varTy id with | some t => svalHasScalar t ((irE id).getD lane .vUndef) | none => True) →
    (∀ sid idx lane, svalHasScalar .float32 ((sc0 sid idx).getD lane .vUndef)) →
    (isEntryBlock = true → ∀ sid idx, sc0 sid idx = [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32]) →
    vlkSound O irE vlk →
    ∀ (prevEmitBb : Nat) (seedVals : List (Nat × SymVal)) (airSt0 : AirExecState)
    (insts : List AirInst),
    airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy
      { vals := seedVals, scratchLog := [], term := .missing, discarded := false, ok := true } (.cont airSt0) →
    (symExecAirBlock mm isVs isEntryBlock maxConstIdx vlk inTy varTy seedVals insts).ok = true →
    airStateMatch O mm env irE sc0 isVs maxConstIdx inTy varTy
      (symExecAirBlock mm isVs isEntryBlock maxConstIdx vlk inTy varTy seedVals insts)
      (evalAirBlock O mm isVs env prevEmitBb airSt0 insts) :=
  Dxmt9AirValidator.symExecAirBlock_sound

-- ── End-to-End IR-to-AIR Validator Soundness ────────────────────────────────

example : ∀ (mm : MathMode) (preIr expIr : IrModule) (air : AirModule) (w : TranslationWitness),
    validateIrToAir mm preIr expIr air w = true ↔
      validateIrToAirWithReason mm preIr expIr air w = .ok () :=
  Dxmt9AirValidator.validateIrToAir_ok_iff

example : ∀ (O : ExtOracle), LawfulOracle O →
    ∀ (mm : MathMode) (env : RuntimeEnv) (expIr : IrModule) (air : AirModule)
    (w : TranslationWitness),
    envWellTyped O expIr.toCfg env →
    (∀ iid info, expIr.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes) →
    (∀ iid kt lanes dt, AirParamRole.input iid kt lanes dt ∈ air.params.toList →
      (env.inputVal iid).length = lanes) →
    validateExpIrToAir mm expIr air w = true →
    ∀ (fuel : Nat) (obs : FinalObs),
    evalIr O mm expIr env fuel = .done obs →
    evalAir O mm air env fuel = .done obs :=
  Dxmt9AirValidator.validateExpIrToAir_sound

example : ∀ (O : ExtOracle), LawfulOracle O →
    ∀ (mm : MathMode) (env : RuntimeEnv) (preIr expIr : IrModule) (air : AirModule)
    (w : TranslationWitness),
    envWellTyped O expIr.toCfg env →
    (∀ iid info, expIr.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes) →
    (∀ iid kt lanes dt, AirParamRole.input iid kt lanes dt ∈ air.params.toList →
      (env.inputVal iid).length = lanes) →
    validateIrToAir mm preIr expIr air w = true →
    ∀ (fuel : Nat) (obs : FinalObs),
    evalIr O mm preIr env fuel = .done obs →
    ∃ fuel', evalAir O mm air env fuel' = .done obs :=
  Dxmt9AirValidator.validateIrToAir_sound

example : ∀ (O : ExtOracle), LawfulOracle O →
    ∀ (mm : MathMode) (env : RuntimeEnv) (preIr expIr : IrModule) (air : AirModule)
    (w : TranslationWitness),
    envWellTyped O expIr.toCfg env →
    (∀ iid info, expIr.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes) →
    (∀ iid kt lanes dt, AirParamRole.input iid kt lanes dt ∈ air.params.toList →
      (env.inputVal iid).length = lanes) →
    validateIrToAir mm preIr expIr air w = true →
    ∀ (fuelIr fuelAir : Nat) (obsIr obsAir : FinalObs),
    evalIr O mm preIr env fuelIr = .done obsIr →
    evalAir O mm air env fuelAir = .done obsAir →
    obsIr = obsAir :=
  Dxmt9AirValidator.validateIrToAir_obs_unique

-- ── Metallib / LLVM Bitcode Verification Soundness ──────────────────────────

example : ∀ (z : Int), decodeZigZag (encodeZigZag z) = z :=
  Dxmt9AirValidator.zigzag_roundtrip

example : ∀ (nextVal absVal : Nat), absVal ≤ nextVal →
    nextVal - (nextVal - absVal) = absVal :=
  Dxmt9AirValidator.relValId_roundtrip

example : ∀ (mtlbBytes : ByteArray) (air : AirModule),
    verifyMetallibMatchesAir mtlbBytes air = .ok () →
    ∃ mtlb bc,
      parseMetallibContainer mtlbBytes = .ok mtlb ∧
      decodeLlvmBitcode mtlb.rawBitcode = .ok bc ∧
      bc.globals.size = air.numGlobals ∧
      bc.functions.size = air.numFunctions ∧
      bc.constants.size = air.constants.size ∧
      bc.blocks.size = air.blocks.size :=
  Dxmt9AirValidator.verifyMetallibMatchesAir_ok_implies_counts

example : ∀ (air : AirModule),
    (verifyMetallibMatchesAir (ByteArray.mk (Array.replicate 100 0)) air).isOk = false :=
  Dxmt9AirValidator.verifyMetallibMatchesAir_rejects_bad_magic

example : ∀ (mtlbBytes : ByteArray) (mode : MathMode) (expIr : IrModule) (air : AirModule),
    verifyMetallibMatchesTrace mtlbBytes mode expIr air = .ok () →
    ∃ mtlb bc mfn entryIdx entryFn outFieldTys,
      parseMetallibContainer mtlbBytes = .ok mtlb ∧
      decodeLlvmBitcode mtlb.rawBitcode = .ok bc ∧
      mtlb.functions = [mfn] ∧
      bc.globals.size = air.numGlobals ∧
      bc.functions.size = air.numFunctions ∧
      bc.functions[entryIdx]? = some entryFn ∧
      mfn.name = entryFn.name ∧
      bc.constants.size = air.constants.size ∧
      bc.blocks.size = air.blocks.size ∧
      verifyBcBlocks bc air = .ok () ∧
      checkAirMetadata bc mfn air (some mode) (some expIr)
        entryIdx entryFn.fnTypeId outFieldTys = .ok () :=
  Dxmt9AirValidator.verifyMetallibMatchesTrace_sound

-- ── Required Negative Control ───────────────────────────────────────────────

example :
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
    checkNoPreAbiSampleFields m = false :=
  Dxmt9AirValidator.neg_air_rejects_pre_abi_sample_fields
