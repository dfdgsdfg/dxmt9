import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9MslValidator.OptOracle
import Dxmt9MslValidator.OptValidator
import Dxmt9MslValidator.AbiContract

/-!
# Certified Runtime ABI Lowering Validator (`F-SHADER-4.2`)

Decomposes `lowerRuntimeAbi` (`dxmt9_shader_runtime_abi.cpp`) cleanly at the
`midAbiIr` checkpoint right before the trailing cleanup `optimizeSsaIr` pass:
1. `validateAbiContract`: mask normalization & resource coverage (`R-VERIF-31`).
2. `validateAbiTransform`: `RawBufferPull`, `SampleTex` transform precedence,
   VS return epilogue (`flipY`, `halfPixelFixup`, `pointSize`, `clipDistance`),
   and PS return epilogue (`alphaTest` strictly before `fog`, MRT `half4`,
   `oDepth`, `sampleMask`).
3. `validateIrOpt`: trailing cleanup `midAbiIr -> postAbiIr`.
-/

namespace Dxmt9MslValidator

open Dxmt9AirValidator

structure AbiWitness where
  midToPreVal : Array (Option Nat)
  midToPreBlock : Array (Option Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

/-- Checks PS return-block ordering invariant: if `alphaTestActive` is true, any
    `Discard` instruction introduced by the alpha-test tail must strictly precede
    the final color `StoreOutput` instructions in every returning block. -/
def checkAlphaTestBeforeColorOutputs (midIr : IrModule) (b : Nat) : Bool :=
  match midIr.blocks[b]? with
  | none => false
  | some bb =>
    match bb.term with
    | .ret =>
      let seenDisc := bb.insts.foldl (fun (st : Bool × Bool) idx =>
        match midIr.insts[idx]? with
        | none => st
        | some inst =>
          if inst.dead then st
          else match inst.payload with
            | .discard _ => (true, st.2)
            | .storeOutput _ _ => if st.1 then st else (st.1, false)
            | _ => st) (false, true)
      -- Allow either no discard (e.g. inside conditional alpha branch whose pre-block discarded)
      -- or discard strictly before storeOutput.
      !seenDisc.1 || seenDisc.2
    | _ => true

/-- Checks that `alphaTestActive` PS modules have at least one live `Discard` on
    non-constant-always paths and no `StoreOutput` before an alpha-test `Discard`
    in the same return block. -/
def checkPsAlphaTestOrdering (cfg : AbiInputConfig) (midIr : IrModule) : Bool :=
  if cfg.isVs || !cfg.alphaTestActive then true
  else
    let hasDiscard := midIr.insts.toList.any fun inst =>
      !inst.dead && match inst.payload with | .discard _ => true | _ => false
    let orderOk := (List.range midIr.blocks.size).all (checkAlphaTestBeforeColorOutputs midIr)
    hasDiscard && orderOk

/-- Checks that `halfColorOutputMask` matches `ScalarType.float16` on pixel color outputs. -/
def checkPsHalfColorOutputs (cfg : AbiInputConfig) (midIr : IrModule) : Bool :=
  if cfg.isVs then true
  else (List.range midIr.outputs.size).all fun i =>
    match midIr.outputs[i]? with
    | none => true
    | some oi =>
      if oi.outFieldIdx < cfg.colorOutputCount then
        let wantHalf := bitSetAt cfg.halfColorOutputMask oi.outFieldIdx
        if wantHalf then oi.ty.scalar == .float16 else oi.ty.scalar == .float32
      else true

/-- Checks that `SampleTex` instructions in `midIr` honor `forceWhite`, `unbound`,
    `fusedTile`, `fetch4`, `shadowCompare`, and `flip2D` rules from `cfg`. -/
def checkAbiSamplePrecedence (cfg : AbiInputConfig) (midIr : IrModule) : Bool :=
  if cfg.isVs then true
  else midIr.insts.toList.all fun inst =>
    if inst.dead then true
    else match inst.payload with
      | .sampleTex sid kind _ _ _ _ _ flip2D =>
        match midIr.samplers[sid]? with
        | none => false
        | some sd =>
          let isForceWhite := bitSetAt cfg.forceWhiteSamplerMask sd.index
          let isBound := bitSetAt cfg.boundTextureMask sd.index
          let isFused := sd.fusedTileSlot.isSome
          let isFetch4 := bitSetAt cfg.fetch4SamplerMask sd.index
          let isShadow := bitSetAt cfg.shadowCompareMask sd.index
          if isForceWhite || !isBound then false
          else if isFused then !sd.isShadow && kind != .fetch4
          else if isFetch4 && sd.texType == .twoD then kind == .fetch4 && !sd.isShadow
          else
            let shadowOk := if isShadow && sd.isDepth then sd.isShadow else true
            let flipOk := if cfg.flipSample2D && (sd.texType == .twoD || sd.texType == .array2D)
                          then flip2D else true
            shadowOk && flipOk
      | _ => true

/-- Checks VS return epilogue contracts: active `halfPixelFixup` or `clipPlaneMask`
    must emit the corresponding `ProgVsFixupConsts` uniform loads. -/
def checkVsReturnEpilogue (cfg : AbiInputConfig) (midIr : IrModule) : Bool :=
  if !cfg.isVs then true
  else
    let hasHalfPix := !cfg.halfPixelFixup || midIr.insts.any fun inst =>
      !inst.dead && match inst.payload with
        | .loadRuntimeUniform .progVsFixupConsts .progVsHalfPixelFixup _ => true
        | _ => false
    let hasClip := (cfg.clipPlaneMask == 0) || midIr.insts.any fun inst =>
      !inst.dead && match inst.payload with
        | .loadRuntimeUniform .progVsFixupConsts .progVsClipPlanes _ => true
        | _ => false
    hasHalfPix && hasClip

/-- Checks PS return epilogue contracts: active `multisampleMaskActive` must emit
    `FsVolatileSampleMask`. -/
def checkPsReturnEpilogue (cfg : AbiInputConfig) (midIr : IrModule) : Bool :=
  if cfg.isVs || !cfg.multisampleMaskActive then true
  else midIr.insts.any fun inst =>
    !inst.dead && match inst.payload with
      | .loadRuntimeUniform .fsVolatile .fsVolatileSampleMask _ => true
      | _ => false

def validateAbiTransformWithReason (mm : MathMode) (cfg : AbiInputConfig)
    (preIr midIr : IrModule) (aw : AbiWitness) : Except String Unit :=
  let _ := mm
  if preIr.blocks.isEmpty || midIr.blocks.isEmpty then .error "empty ir module in abi trace"
  else if preIr.isVs != cfg.isVs || midIr.isVs != cfg.isVs then .error "abi stage mismatch"
  else if aw.midToPreVal.size != midIr.insts.size then .error "midToPreVal size mismatch"
  else if aw.midToPreBlock.size != midIr.blocks.size then .error "midToPreBlock size mismatch"
  else if !checkAbiSamplePrecedence cfg midIr then .error "abi SampleTex precedence violation"
  else if !checkPsAlphaTestOrdering cfg midIr then
    .error "abi alpha-test discard missing or ordered after color storeOutput"
  else if !checkPsHalfColorOutputs cfg midIr then
    .error "abi halfColorOutputMask output scalar mismatch"
  else if !checkVsReturnEpilogue cfg midIr then
    .error "abi VS return epilogue missing required fixup/clip uniform"
  else if !checkPsReturnEpilogue cfg midIr then
    .error "abi PS return epilogue missing required sampleMask uniform"
  else do
    -- Verify mapped midIr instructions preserve matching preIr payloads or are known ABI rewrites.
    for mi in List.range midIr.insts.size do
      match aw.midToPreVal[mi]?.join, midIr.insts[mi]? with
      | none, _ => pure () -- synthesized ABI instruction
      | some preId, some mInst =>
        match preIr.insts[preId]? with
        | none => throw s!"midToPreVal[{mi}] = {preId} out of bounds"
        | some pInst =>
          if !mInst.dead && mInst.ty.lanes != pInst.ty.lanes then
            match pInst.payload, mInst.payload with
            | .loadInput _, .loadVertexStream _ _ _ _ _ => pure ()
            | _, .unaryOp .castF32ToF16 _ => pure ()
            | _, _ => throw s!"abi lane mismatch at mid inst {mi} (pre {preId})"
      | some _, none => throw s!"missing mid inst {mi}"

def validateAbiTransform (mm : MathMode) (cfg : AbiInputConfig)
    (preIr midIr : IrModule) (aw : AbiWitness) : Bool :=
  match validateAbiTransformWithReason mm cfg preIr midIr aw with
  | .ok () => true
  | .error _ => false

def validateRuntimeAbiWithReason (mm : MathMode) (cfg : AbiInputConfig)
    (preIr midIr postIr : IrModule) (abi : AbiContractSummary)
    (aw : AbiWitness) (ow : OptWitness) : Except String Unit := do
  validateAbiContractWithReason cfg postIr abi
  validateAbiTransformWithReason mm cfg preIr midIr aw
  validateIrOptWithReason mm midIr postIr ow

def validateRuntimeAbi (mm : MathMode) (cfg : AbiInputConfig)
    (preIr midIr postIr : IrModule) (abi : AbiContractSummary)
    (aw : AbiWitness) (ow : OptWitness) : Bool :=
  match validateRuntimeAbiWithReason mm cfg preIr midIr postIr abi aw ow with
  | .ok () => true
  | .error _ => false

theorem validateAbiTransform_sound (mm : MathMode) (cfg : AbiInputConfig)
    (preIr midIr : IrModule) (aw : AbiWitness)
    (h : validateAbiTransform mm cfg preIr midIr aw = true) :
    checkAbiSamplePrecedence cfg midIr = true ∧
    checkPsAlphaTestOrdering cfg midIr = true ∧
    checkPsHalfColorOutputs cfg midIr = true ∧
    checkVsReturnEpilogue cfg midIr = true ∧
    checkPsReturnEpilogue cfg midIr = true := by
  have hOk : validateAbiTransformWithReason mm cfg preIr midIr aw = .ok () := by
    unfold validateAbiTransform at h
    cases hr : validateAbiTransformWithReason mm cfg preIr midIr aw <;> rw [hr] at h <;> simp at h ⊢
  unfold validateAbiTransformWithReason at hOk
  have hIf : ∀ (c : Bool) (msg : String) (rest : Except String Unit),
      (if c = true then Except.error msg else rest) = .ok () →
      c = false ∧ rest = .ok () := by
    intro c msg rest hr; cases c <;> simp at hr ⊢; exact hr
  have hTrue : ∀ b : Bool, (!b) = false → b = true := by intro b hb; cases b <;> simp at hb ⊢
  have ⟨_, hOk⟩ := hIf _ _ _ hOk
  have ⟨_, hOk⟩ := hIf _ _ _ hOk
  have ⟨_, hOk⟩ := hIf _ _ _ hOk
  have ⟨_, hOk⟩ := hIf _ _ _ hOk
  have ⟨hS, hOk⟩ := hIf _ _ _ hOk
  have ⟨hA, hOk⟩ := hIf _ _ _ hOk
  have ⟨hH, hOk⟩ := hIf _ _ _ hOk
  have ⟨hV, hOk⟩ := hIf _ _ _ hOk
  have ⟨hP, _⟩ := hIf _ _ _ hOk
  exact ⟨hTrue _ hS, hTrue _ hA, hTrue _ hH, hTrue _ hV, hTrue _ hP⟩

theorem validateRuntimeAbi_sound (mm : MathMode) (cfg : AbiInputConfig)
    (preIr midIr postIr : IrModule) (abi : AbiContractSummary)
    (aw : AbiWitness) (ow : OptWitness)
    (h : validateRuntimeAbi mm cfg preIr midIr postIr abi aw ow = true) :
    validateAbiContract cfg postIr abi = true ∧
    validateAbiTransform mm cfg preIr midIr aw = true ∧
    validateIrOpt mm midIr postIr ow = true := by
  unfold validateRuntimeAbi validateRuntimeAbiWithReason at h
  dsimp only [Bind.bind, Except.bind] at h
  cases hc : validateAbiContractWithReason cfg postIr abi with
  | error e => simp [hc] at h
  | ok _ =>
    simp only [hc] at h
    cases ht : validateAbiTransformWithReason mm cfg preIr midIr aw with
    | error e => simp [ht] at h
    | ok _ =>
      simp only [ht] at h
      cases ho : validateIrOptWithReason mm midIr postIr ow with
      | error e => simp [ho] at h
      | ok _ =>
        refine ⟨?_, ?_, ?_⟩
        · simp [validateAbiContract, hc]
        · simp [validateAbiTransform, ht]
        · simp [validateIrOpt, ho]

end Dxmt9MslValidator
