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
      | .sampleTex sid kind _ _ _ _ _ flip2D allowPs1Proj bumpDelta =>
        match midIr.samplers[sid]? with
        | none => false
        | some sd =>
          let isForceWhite := bitSetAt cfg.forceWhiteSamplerMask sd.index
          let isBound := bitSetAt cfg.boundTextureMask sd.index
          let isFused := sd.fusedTileSlot.isSome
          let isFetch4 := bitSetAt cfg.fetch4SamplerMask sd.index
          let isShadow := bitSetAt cfg.shadowCompareMask sd.index
          if allowPs1Proj || bumpDelta.isSome then false
          else if isForceWhite || !isBound then false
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

/-- Returns `(needsX8AlphaOne, floatOneFillCode)` for `sdIdx` on the active stage
    (VS VTF occupies global slots `16..19`, PS occupies `0..15`). -/
def stageExpectedOneFill (cfg : AbiInputConfig) (sdIdx : Nat) : Bool × Nat :=
  let globalStage := if cfg.isVs then 16 + sdIdx else sdIdx
  if globalStage >= 20 then (false, 0)
  else
    let needsX8 := bitSetAt cfg.x8AlphaOneMask globalStage
    let floatFill := (cfg.floatRtOneFillPacked >>> (globalStage * 2)) &&& 3
    (needsX8, floatFill)

/-- Exact 4-site allowlist of value-producing pre-ABI instructions that
    `lowerRuntimeAbiImpl` may kill and replace with synthesized instructions. -/
def isKilledAllowlistedValuePreInst (cfg : AbiInputConfig) (preIr : IrModule)
    (pInst : IrInst) : Bool :=
  match pInst.payload with
  | .loadInput inId =>
    if cfg.isVs then cfg.isRawBufferPull
    else cfg.hasPointCoordInput &&
      (preIr.inputs[inId]?.map (·.kindTag) == some 0)
  | .unaryOp op src =>
    !cfg.isVs && (op == .ddx || op == .ddy) &&
      match preIr.insts[src]? with
      | some sInst =>
        match sInst.payload with
        | .loadInput inId => preIr.inputs[inId]?.map (·.kindTag) == some 1
        | _ => false
      | none => false
  | .sampleTex sid _ _ _ _ _ _ _ _ _ =>
    if !cfg.isVs then true
    else match preIr.samplers[sid]? with
      | some sd =>
        let (needsX8, floatFill) := stageExpectedOneFill cfg sd.index
        needsX8 || floatFill != 0
      | none => false
  | _ => false

/-- Exact 5-site allowlist of pre-ABI instructions that `lowerRuntimeAbiImpl`
    may mark `dead = true`: the 4 value-producing rewrite sites above plus
    return-block `StoreOutput` replaced by the VS/PS return epilogue. -/
def isKilledAllowlistedPreInst (cfg : AbiInputConfig) (preIr : IrModule)
    (isRetBlock : Bool) (pInst : IrInst) : Bool :=
  if isKilledAllowlistedValuePreInst cfg preIr pInst then true
  else match pInst.payload with
    | .storeOutput _ _ => isRetBlock
    | _ => false

private def abiValRefMatches (cfg : AbiInputConfig) (preIr : IrModule)
    (aw : AbiWitness) (preRef midRef : Nat) : Bool :=
  match aw.midToPreVal[midRef]?.join with
  | some p => p == preRef
  | none =>
    match preIr.insts[preRef]? with
    | some pInst => isKilledAllowlistedValuePreInst cfg preIr pInst
    | none => false

private def abiOptValRefMatches (cfg : AbiInputConfig) (preIr : IrModule)
    (aw : AbiWitness) (preRef midRef : Option Nat) : Bool :=
  match preRef, midRef with
  | none, none => true
  | some p, some m => abiValRefMatches cfg preIr aw p m
  | _, _ => false

private def abiPhiIncomingMatches (cfg : AbiInputConfig) (preIr : IrModule)
    (aw : AbiWitness) : List (Nat × Nat) → List (Nat × Nat) → Bool
  | [], [] => true
  | (pPred, pVal) :: ps, (mPred, mVal) :: ms =>
    pPred == mPred && abiValRefMatches cfg preIr aw pVal mVal &&
      abiPhiIncomingMatches cfg preIr aw ps ms
  | _, _ => false

private def abiPayloadMatches (cfg : AbiInputConfig) (preIr : IrModule)
    (aw : AbiWitness) (pPay mPay : IrPayload) : Bool :=
  let v := abiValRefMatches cfg preIr aw
  let ov := abiOptValRefMatches cfg preIr aw
  match pPay, mPay with
  | .constFloat b1, .constFloat b2 => b1 == b2
  | .constFloat4 a0 a1 a2 a3, .constFloat4 b0 b1 b2 b3 =>
    a0 == b0 && a1 == b1 && a2 == b2 && a3 == b3
  | .constInt w1, .constInt w2 => w1 == w2
  | .constUInt w1, .constUInt w2 => w1 == w2
  | .constBool b1, .constBool b2 => b1 == b2
  | .loadInput i1, .loadInput i2 => i1 == i2
  | .loadConstFloat i1 r1, .loadConstFloat i2 r2 => i1 == i2 && ov r1 r2
  | .loadConstInt i1, .loadConstInt i2 => i1 == i2
  | .loadConstBool i1, .loadConstBool i2 => i1 == i2
  | .loadScratch s1 i1, .loadScratch s2 i2 => s1 == s2 && v i1 i2
  | .storeScratch s1 i1 val1 m1, .storeScratch s2 i2 val2 m2 =>
    s1 == s2 && m1 == m2 && v i1 i2 && v val1 val2
  | .unaryOp op1 s1, .unaryOp op2 s2 => op1 == op2 && v s1 s2
  | .binaryOp op1 l1 r1, .binaryOp op2 l2 r2 => op1 == op2 && v l1 l2 && v r1 r2
  | .ternaryOp op1 a1 b1 c1, .ternaryOp op2 a2 b2 c2 =>
    op1 == op2 && v a1 a2 && v b1 b2 && v c1 c2
  | .swizzle s1 l0 l1 l2 l3 o1, .swizzle s2 m0 m1 m2 m3 o2 =>
    l0 == m0 && l1 == m1 && l2 == m2 && l3 == m3 && o1 == o2 && v s1 s2
  | .extractLane s1 l1, .extractLane s2 l2 => l1 == l2 && v s1 s2
  | .constructVec e0 e1 e2 e3 c1, .constructVec f0 f1 f2 f3 c2 =>
    c1 == c2 &&
      (c1 < 1 || v e0 f0) && (c1 < 2 || v e1 f1) &&
      (c1 < 3 || v e2 f2) && (c1 < 4 || v e3 f3)
  | .writeMaskMerge b1 val1 m1, .writeMaskMerge b2 val2 m2 =>
    m1 == m2 && v b1 b2 && v val1 val2
  | .sampleTex s1 k1 c1 b1 dx1 dy1 pr1 fl1 ap1 bd1,
    .sampleTex s2 k2 c2 b2 dx2 dy2 pr2 fl2 ap2 bd2 =>
    s1 == s2 && k1 == k2 && pr1 == pr2 && fl1 == fl2 && ap1 == ap2 &&
      v c1 c2 && ov b1 b2 && ov dx1 dx2 && ov dy1 dy2 && ov bd1 bd2
  | .discard c1, .discard c2 => ov c1 c2
  | .storeOutput o1 val1, .storeOutput o2 val2 => o1 == o2 && v val1 val2
  | .loadRuntimeUniform s1 f1 i1, .loadRuntimeUniform s2 f2 i2 =>
    s1 == s2 && f1 == f2 && i1 == i2
  | .loadFunctionConstant id1, .loadFunctionConstant id2 => id1 == id2
  | .loadVertexStream st1 off1 dt1 str1 i1, .loadVertexStream st2 off2 dt2 str2 i2 =>
    st1 == st2 && off1 == off2 && dt1 == dt2 && str1 == str2 && v i1 i2
  | .phi inc1, .phi inc2 => abiPhiIncomingMatches cfg preIr aw inc1 inc2
  | _, _ => false

def isForbiddenSynthesizedPayload (isRetBlock : Bool) (pay : IrPayload) : Bool :=
  match pay with
  | .storeScratch _ _ _ _ => true
  | .phi _ => true
  | .storeOutput _ _ => !isRetBlock
  | .discard _ => !isRetBlock
  | _ => false

private def abiNonPhiOperands : IrPayload → List Nat
  | .loadConstFloat _ (some r) => [r]
  | .loadScratch _ idx => [idx]
  | .storeScratch _ idx val _ => [idx, val]
  | .unaryOp _ s => [s]
  | .binaryOp _ l r => [l, r]
  | .ternaryOp _ a b c => [a, b, c]
  | .swizzle s _ _ _ _ _ => [s]
  | .extractLane s _ => [s]
  | .constructVec e0 e1 e2 e3 cnt =>
    (if cnt > 0 then [e0] else []) ++ (if cnt > 1 then [e1] else []) ++
    (if cnt > 2 then [e2] else []) ++ (if cnt > 3 then [e3] else [])
  | .writeMaskMerge b val _ => [b, val]
  | .sampleTex _ _ c bias dx dy _ _ _ bd =>
    [c] ++ bias.toList ++ dx.toList ++ dy.toList ++ bd.toList
  | .discard (some c) => [c]
  | .storeOutput _ val => [val]
  | _ => []

private def buildInstToBlock (ir : IrModule) : Array (Option Nat) :=
  let init : Array (Option Nat) := Array.replicate ir.insts.size none
  (List.range ir.blocks.size).foldl (fun acc b =>
    match ir.blocks[b]? with
    | none => acc
    | some bb =>
      bb.insts.foldl (fun a idx =>
        if idx < a.size then a.set! idx (some b) else a) acc) init

private def checkAbiDeclsConsistent (cfg : AbiInputConfig) (preIr midIr : IrModule) :
    Except String Unit := do
  if preIr.isVs != midIr.isVs || preIr.major != midIr.major || preIr.minor != midIr.minor then
    throw "abi decl stage/version mismatch"
  if preIr.maxConstIdx != midIr.maxConstIdx then
    throw "abi decl maxConstIdx mismatch"
  if preIr.hasRuntimeConstWrites != midIr.hasRuntimeConstWrites then
    throw "abi decl hasRuntimeConstWrites mismatch"
  if preIr.defFloats != midIr.defFloats then
    throw "abi decl defFloats mismatch"
  if preIr.scratchCounts != midIr.scratchCounts then
    throw "abi decl scratchCounts mismatch"
  if midIr.useDirectBanks != cfg.useDirectBanks then
    throw "abi decl useDirectBanks mismatch"
  if midIr.useCompactInt != cfg.useCompactInt then
    throw "abi decl useCompactInt mismatch"
  if midIr.isRawBufferPull != (cfg.isVs && cfg.isRawBufferPull) then
    throw "abi decl isRawBufferPull mismatch"
  if preIr.samplers.size != midIr.samplers.size then
    throw "abi decl sampler count mismatch"
  for i in List.range preIr.samplers.size do
    match preIr.samplers[i]?, midIr.samplers[i]? with
    | some ps, some ms =>
      if ms.index != ps.index || ms.texType != ps.texType then
        throw s!"abi decl sampler {i} index/texType mismatch"
    | _, _ => throw s!"abi decl missing sampler {i}"
  if midIr.inputs.size < preIr.inputs.size then
    throw "abi decl inputs shrunk"
  for i in List.range preIr.inputs.size do
    match preIr.inputs[i]?, midIr.inputs[i]? with
    | some pi, some mi =>
      if mi.id != pi.id || mi.regIdx != pi.regIdx || mi.ty != pi.ty then
        throw s!"abi decl input {i} id/regIdx/ty mismatch"
      if cfg.isVs then
        if mi.kindTag != pi.kindTag then
          throw s!"abi decl VS input {i} kindTag mismatch"
      else if pi.kindTag == 1 || pi.kindTag == 2 || pi.kindTag == 3 then
        if mi.kindTag != pi.kindTag then
          throw s!"abi decl PS special input {i} kindTag mismatch"
      else if pi.kindTag == 0 then
        if mi.kindTag < 1 || mi.kindTag > 8 then
          throw s!"abi decl PS input {i} resolved kindTag {mi.kindTag} invalid"
        if mi.kindTag == 5 && mi.ty.lanes != 1 then
          throw s!"abi decl PS scalar input {i} kindTag=5 requires lanes=1"
        if mi.kindTag == 4 && mi.ty.lanes != 4 then
          throw s!"abi decl PS vector input {i} kindTag=4 requires lanes=4"
      else if mi.kindTag != pi.kindTag then
        throw s!"abi decl PS input {i} kindTag mismatch"
    | _, _ => throw s!"abi decl missing input {i}"
  for i in List.range (midIr.inputs.size - preIr.inputs.size) do
    let idx := preIr.inputs.size + i
    if cfg.isVs then throw s!"abi decl unexpected added VS input {idx}"
    match midIr.inputs[idx]? with
    | none => throw s!"abi decl missing added input {idx}"
    | some mi =>
      if mi.id != idx then throw s!"abi decl added input {idx} id mismatch"
      let okVpos := mi.kindTag == 1 && (cfg.fogActive || cfg.writesDepth || cfg.ditherTargetPacked != 0)
      let okPt := mi.kindTag == 3 && cfg.hasPointCoordInput
      let okFog := cfg.fogActive && (mi.kindTag == 4 || mi.kindTag == 5 || mi.kindTag == 6 ||
                                     mi.kindTag == 7 || mi.kindTag == 8)
      if !okVpos && !okPt && !okFog then
        throw s!"abi decl unauthorized added PS input {idx} kindTag={mi.kindTag}"
  if midIr.outFieldCount != midIr.outputs.size then
    throw "abi decl outFieldCount mismatch"
  for i in List.range midIr.outputs.size do
    match midIr.outputs[i]? with
    | none => throw s!"abi decl missing output {i}"
    | some mo =>
      if mo.id != i || mo.outFieldIdx != i then
        throw s!"abi decl output {i} id/outFieldIdx mismatch"
  if !cfg.isVs then
    let expCount := cfg.colorOutputCount + (if cfg.writesDepth then 1 else 0) +
                    (if cfg.multisampleMaskActive then 1 else 0)
    if midIr.outputs.size != expCount then
      throw s!"abi decl PS output count {midIr.outputs.size} != {expCount}"
    for i in List.range cfg.colorOutputCount do
      match midIr.outputs[i]? with
      | some mo =>
        let expSc : ScalarType := if i < 4 && bitSetAt cfg.halfColorOutputMask i then .float16 else .float32
        if mo.ty.lanes != 4 || mo.ty.scalar != expSc then
          throw s!"abi decl PS color output {i} type mismatch"
        if mo.semTag != 0 && (mo.semTag != 2 || mo.semIdx != i) then
          throw s!"abi decl PS color output {i} semantic mismatch ({mo.semTag},{mo.semIdx})"
      | none => throw s!"abi decl missing PS color output {i}"
    let mut nextOut := cfg.colorOutputCount
    if cfg.writesDepth then
      match midIr.outputs[nextOut]? with
      | some mo =>
        if mo.ty != ⟨.float32, 1⟩ then
          throw s!"abi decl PS depth output {nextOut} must be f32x1"
        if mo.semTag != 0 && (mo.semTag != 3 || mo.semIdx != 0) then
          throw s!"abi decl PS depth output {nextOut} semantic mismatch ({mo.semTag},{mo.semIdx})"
      | none => throw s!"abi decl missing PS depth output {nextOut}"
      nextOut := nextOut + 1
    if cfg.multisampleMaskActive then
      match midIr.outputs[nextOut]? with
      | some mo =>
        if mo.ty != ⟨.uint32, 1⟩ then
          throw s!"abi decl PS sampleMask output {nextOut} must be u32x1"
        if mo.semTag != 0 && (mo.semTag != 9 || mo.semIdx != 0) then
          throw s!"abi decl PS sampleMask output {nextOut} semantic mismatch ({mo.semTag},{mo.semIdx})"
      | none => throw s!"abi decl missing PS sampleMask output {nextOut}"
  else
    if midIr.outputs.isEmpty then throw "abi decl VS must have position output"
    match midIr.outputs[0]? with
    | some mo0 =>
      if mo0.ty != ⟨.float32, 4⟩ then throw "abi decl VS output 0 must be f32x4"
      if mo0.semTag != 0 && (mo0.semTag != 1 || mo0.semIdx != 0) then
        throw s!"abi decl VS output 0 semantic mismatch ({mo0.semTag},{mo0.semIdx})"
    | none => throw "abi decl missing VS output 0"
    for i in List.range midIr.outputs.size do
      match midIr.outputs[i]? with
      | some mo =>
        if mo.ty.scalar != .float32 || (mo.ty.lanes != 1 && mo.ty.lanes != 4) then
          throw s!"abi decl VS output {i} must be f32x1 or f32x4"
      | none => throw s!"abi decl missing VS output {i}"

private def isSynthConstOneF32 (midIr : IrModule) (aw : AbiWitness) (id : Nat) : Bool :=
  (aw.midToPreVal[id]?.join).isNone &&
  match midIr.insts[id]? with
  | some inst => !inst.dead && inst.payload == .constFloat 0x3f800000
  | none => false

private def isSynthExtractOf (midIr : IrModule) (aw : AbiWitness) (id expectedSrc lane : Nat) :
    Bool :=
  (aw.midToPreVal[id]?.join).isNone &&
  match midIr.insts[id]? with
  | some inst => !inst.dead && inst.payload == .extractLane expectedSrc lane
  | none => false

private def unwrapSynthConstruct (midIr : IrModule) (aw : AbiWitness) (id : Nat)
    (checkLanes : Nat → Nat → Nat → Nat → Option Nat) : Option Nat :=
  if (aw.midToPreVal[id]?.join).isSome then none
  else match midIr.insts[id]? with
    | some inst =>
      if inst.dead then none
      else match inst.payload with
        | .constructVec e0 e1 e2 e3 4 => checkLanes e0 e1 e2 e3
        | _ => none
    | none => none

private def unwrapExactSampleFill (midIr : IrModule) (aw : AbiWitness) (id : Nat)
    (expectDepthSplat expectX8 : Bool) (floatFill : Nat) : Except String Nat := do
  let mut cur := id
  if floatFill == 1 then
    match unwrapSynthConstruct midIr aw cur fun e0 e1 e2 e3 =>
      if isSynthConstOneF32 midIr aw e1 && isSynthConstOneF32 midIr aw e2 &&
         isSynthConstOneF32 midIr aw e3 then
        match midIr.insts[e0]? with
        | some inst =>
          if !inst.dead && (aw.midToPreVal[e0]?.join).isNone then
            match inst.payload with
            | .extractLane src 0 => some src
            | _ => none
          else none
        | none => none
      else none with
    | some prev => cur := prev
    | none => throw s!"rewritten sample {id} missing float R one-fill (r,1,1,1)"
  else if floatFill == 2 then
    match unwrapSynthConstruct midIr aw cur fun e0 e1 e2 e3 =>
      if isSynthConstOneF32 midIr aw e2 && isSynthConstOneF32 midIr aw e3 then
        match midIr.insts[e0]? with
        | some inst =>
          if !inst.dead && (aw.midToPreVal[e0]?.join).isNone then
            match inst.payload with
            | .extractLane src 0 =>
              if isSynthExtractOf midIr aw e1 src 1 then some src else none
            | _ => none
          else none
        | none => none
      else none with
    | some prev => cur := prev
    | none => throw s!"rewritten sample {id} missing float RG one-fill (r,g,1,1)"
  if expectX8 then
    match unwrapSynthConstruct midIr aw cur fun e0 e1 e2 e3 =>
      if isSynthConstOneF32 midIr aw e3 then
        match midIr.insts[e0]? with
        | some inst =>
          if !inst.dead && (aw.midToPreVal[e0]?.join).isNone then
            match inst.payload with
            | .extractLane src 0 =>
              if isSynthExtractOf midIr aw e1 src 1 && isSynthExtractOf midIr aw e2 src 2 then
                some src
              else none
            | _ => none
          else none
        | none => none
      else none with
    | some prev => cur := prev
    | none => throw s!"rewritten sample {id} missing x8 alpha one-fill (r,g,b,1)"
  if expectDepthSplat then
    match unwrapSynthConstruct midIr aw cur fun e0 e1 e2 e3 =>
      if isSynthConstOneF32 midIr aw e3 then
        match midIr.insts[e0]? with
        | some inst =>
          if !inst.dead && (aw.midToPreVal[e0]?.join).isNone then
            match inst.payload with
            | .extractLane src 0 =>
              if isSynthExtractOf midIr aw e1 src 0 && isSynthExtractOf midIr aw e2 src 0 then
                some src
              else none
            | _ => none
          else none
        | none => none
      else none with
    | some prev => cur := prev
    | none => throw s!"rewritten sample {id} missing depth splat (d,d,d,1)"
  return cur

private def checkRewrittenSampleTex (cfg : AbiInputConfig) (preIr midIr : IrModule)
    (aw : AbiWitness) (preId midRef : Nat) : Except String Unit := do
  match preIr.insts[preId]?, midIr.insts[midRef]? with
  | some pInst, some mInst =>
    match pInst.payload with
    | .sampleTex preSid preKind _ _ _ _ preProj preFlip _ _ =>
      if mInst.dead then throw s!"rewritten sample replacement {midRef} is dead"
      match midIr.samplers[preSid]? with
      | none => throw s!"rewritten sample pre sampler {preSid} out of bounds"
      | some sd =>
        let (needsX8, rawFloatFill) := stageExpectedOneFill cfg sd.index
        if cfg.isVs then
          if !needsX8 && rawFloatFill == 0 then
            throw s!"VS rewritten sample {midRef} has no active x8/float one-fill"
          let baseId ← unwrapExactSampleFill midIr aw midRef false needsX8 rawFloatFill
          if (aw.midToPreVal[baseId]?.join).isSome then
            throw s!"VS rewritten sample {baseId} must be synthesized"
          match midIr.insts[baseId]? with
          | some bInst =>
            if bInst.dead then throw s!"VS rewritten sample base {baseId} is dead"
            match bInst.payload with
            | .sampleTex midSid midKind _ _ _ _ midProj midFlip midAp midBd =>
              if midSid != preSid then
                throw s!"VS rewritten sample {midRef} swapped sampler {midSid} != {preSid}"
              if midAp || midBd.isSome then
                throw s!"VS rewritten sample {midRef} retained pre-ABI fields"
              if midKind != preKind then
                throw s!"VS rewritten sample {midRef} kind mismatch"
              if midProj != preProj then
                throw s!"VS rewritten sample {midRef} projected mismatch"
              if midFlip != preFlip then
                throw s!"VS rewritten sample {midRef} flip2D mismatch"
            | _ => throw s!"VS rewritten sample {midRef} base {baseId} is not SampleTex"
          | none => throw s!"VS rewritten sample base {baseId} out of bounds"
        else
          let isForceWhite := bitSetAt cfg.forceWhiteSamplerMask sd.index
          let isBound := bitSetAt cfg.boundTextureMask sd.index
          if isForceWhite then
            if mInst.payload != .constFloat4 0x3f800000 0x3f800000 0x3f800000 0x3f800000 then
              throw s!"forceWhite sample {midRef} must be (1,1,1,1)"
          else if !isBound then
            if mInst.payload != .constFloat4 0 0 0 0x3f800000 then
              throw s!"unbound sample {midRef} must be (0,0,0,1)"
          else
            let isFused := sd.fusedTileSlot.isSome
            let isFetch4 := !isFused && bitSetAt cfg.fetch4SamplerMask sd.index && sd.texType == .twoD
            let expDepthSplat := !isFetch4 && sd.isDepth && sd.texType == .twoD
            let expFloatFill := if !isFetch4 then rawFloatFill else 0
            let baseId ← unwrapExactSampleFill midIr aw midRef expDepthSplat needsX8 expFloatFill
            if (aw.midToPreVal[baseId]?.join).isSome then
              throw s!"rewritten sample {baseId} must be synthesized"
            match midIr.insts[baseId]? with
            | some bInst =>
              if bInst.dead then throw s!"rewritten sample base {baseId} is dead"
              match bInst.payload with
              | .sampleTex midSid midKind _ _ _ _ midProj midFlip midAp midBd =>
                if midSid != preSid then
                  throw s!"rewritten sample {midRef} swapped sampler {midSid} != {preSid}"
                if midAp || midBd.isSome then
                  throw s!"rewritten sample {midRef} retained pre-ABI fields"
                let expFlip := if isFused then false else cfg.flipSample2D
                let expProj := if isFused then false else (preKind == .project && sd.texType != .cube)
                let expKind : SampleKind :=
                  if isFused then .plain
                  else if isFetch4 then .fetch4
                  else if !sd.isShadow && cfg.samplerLodBias &&
                          (preKind == .plain || preKind == .project || preKind == .bias) then .bias
                  else preKind
                if midFlip != expFlip then
                  throw s!"rewritten sample {midRef} flip2D mismatch ({midFlip} vs {expFlip})"
                if midProj != expProj then
                  throw s!"rewritten sample {midRef} projected mismatch ({midProj} vs {expProj})"
                if midKind != expKind then
                  throw s!"rewritten sample {midRef} kind mismatch"
              | _ => throw s!"rewritten sample {midRef} base {baseId} is not SampleTex"
            | none => throw s!"rewritten sample base {baseId} out of bounds"
    | _ => pure ()
  | _, _ => throw s!"rewritten sample ref out of bounds ({preId}, {midRef})"

private def collectSynthConePreRoots (midIr : IrModule) (aw : AbiWitness)
    (replacedMidToPre : Array (Option Nat)) : Nat → Nat → List Nat → List Nat
  | 0, _, acc => acc
  | fuel + 1, id, acc =>
    match aw.midToPreVal[id]?.join with
    | some preId => if acc.contains preId then acc else preId :: acc
    | none =>
      match replacedMidToPre[id]?.join with
      | some preId => if acc.contains preId then acc else preId :: acc
      | none =>
        match midIr.insts[id]? with
        | none => acc
        | some inst =>
          (abiNonPhiOperands inst.payload).foldl
            (fun a u => collectSynthConePreRoots midIr aw replacedMidToPre fuel u a) acc

private def synthConeReadsRewrittenLeafInput (cfg : AbiInputConfig) (midIr : IrModule) :
    Nat → Nat → Bool
  | 0, _ => false
  | fuel + 1, id =>
    match midIr.insts[id]? with
    | none => false
    | some inst =>
      if inst.dead then false
      else
        let hit :=
          match inst.payload with
          | .loadInput inId =>
            !cfg.isVs && cfg.hasPointCoordInput &&
              (midIr.inputs[inId]?.map (·.kindTag) == some 3)
          | .loadVertexStream .. => cfg.isVs && cfg.isRawBufferPull
          | _ => false
        hit || (abiNonPhiOperands inst.payload).any
          (fun u => synthConeReadsRewrittenLeafInput cfg midIr fuel u)

private def expandAllowedPreRoots (cfg : AbiInputConfig) (preIr : IrModule) :
    Nat → Nat → List Nat → List Nat
  | 0, _, acc => acc
  | fuel + 1, pId, acc =>
    let acc1 := if acc.contains pId then acc else pId :: acc
    match preIr.insts[pId]? with
    | some pi =>
      if isKilledAllowlistedValuePreInst cfg preIr pi then
        (abiNonPhiOperands pi.payload).foldl
          (fun a u => expandAllowedPreRoots cfg preIr fuel u a) acc1
      else acc1
    | none => acc1

private def isAllowedAlphaTestDiscard (cfg : AbiInputConfig) (midIr : IrModule)
    (isRet : Bool) (pay : IrPayload) : Bool :=
  if !isRet || cfg.isVs || !cfg.alphaTestActive then false
  else match pay with
    | .discard (some cid) =>
      match midIr.insts[cid]? with
      | some ci => !ci.dead && match ci.payload with | .binaryOp .and _ _ => true | _ => false
      | none => false
    | _ => false

private def abiCheckTermMatch (cfg : AbiInputConfig) (preIr : IrModule)
    (aw : AbiWitness) (pTerm mTerm : IrTerm) : Bool :=
  match pTerm, mTerm with
  | .ret, .ret => true
  | .br t1, .br t2 => t1 == t2
  | .condBr c1 t1 e1, .condBr c2 t2 e2 =>
    t1 == t2 && e1 == e2 && abiValRefMatches cfg preIr aw c1 c2
  | _, _ => false

private def collectUnmappedPair (preIr : IrModule) (aw : AbiWitness)
    (preRef midRef : Nat) (acc : List (Nat × Nat)) : List (Nat × Nat) :=
  if (aw.midToPreVal[midRef]?.join).isSome then acc
  else match preIr.insts[preRef]? with
    | some pInst =>
      match pInst.payload with
      | .sampleTex .. => if acc.contains (preRef, midRef) then acc else (preRef, midRef) :: acc
      | _ => acc
    | none => acc

private def collectOptUnmappedPair (preIr : IrModule) (aw : AbiWitness)
    (preRef midRef : Option Nat) (acc : List (Nat × Nat)) : List (Nat × Nat) :=
  match preRef, midRef with
  | some p, some m => collectUnmappedPair preIr aw p m acc
  | _, _ => acc

private def collectPayloadSamplePairs (preIr : IrModule) (aw : AbiWitness)
    (pPay mPay : IrPayload) (acc : List (Nat × Nat)) : List (Nat × Nat) :=
  let v := collectUnmappedPair preIr aw
  let ov := collectOptUnmappedPair preIr aw
  match pPay, mPay with
  | .loadConstFloat _ r1, .loadConstFloat _ r2 => ov r1 r2 acc
  | .loadScratch _ i1, .loadScratch _ i2 => v i1 i2 acc
  | .storeScratch _ i1 val1 _, .storeScratch _ i2 val2 _ => v val1 val2 (v i1 i2 acc)
  | .unaryOp _ s1, .unaryOp _ s2 => v s1 s2 acc
  | .binaryOp _ l1 r1, .binaryOp _ l2 r2 => v r1 r2 (v l1 l2 acc)
  | .ternaryOp _ a1 b1 c1, .ternaryOp _ a2 b2 c2 => v c1 c2 (v b1 b2 (v a1 a2 acc))
  | .swizzle s1 .., .swizzle s2 .. => v s1 s2 acc
  | .extractLane s1 _, .extractLane s2 _ => v s1 s2 acc
  | .constructVec e0 e1 e2 e3 c1, .constructVec f0 f1 f2 f3 _ =>
    let a0 := if c1 >= 1 then v e0 f0 acc else acc
    let a1 := if c1 >= 2 then v e1 f1 a0 else a0
    let a2 := if c1 >= 3 then v e2 f2 a1 else a1
    if c1 >= 4 then v e3 f3 a2 else a2
  | .writeMaskMerge b1 val1 _, .writeMaskMerge b2 val2 _ => v val1 val2 (v b1 b2 acc)
  | .sampleTex _ _ c1 b1 dx1 dy1 _ _ _ bd1, .sampleTex _ _ c2 b2 dx2 dy2 _ _ _ bd2 =>
    ov bd1 bd2 (ov dy1 dy2 (ov dx1 dx2 (ov b1 b2 (v c1 c2 acc))))
  | .discard c1, .discard c2 => ov c1 c2 acc
  | .storeOutput _ val1, .storeOutput _ val2 => v val1 val2 acc
  | .loadVertexStream _ _ _ _ i1, .loadVertexStream _ _ _ _ i2 => v i1 i2 acc
  | .phi inc1, .phi inc2 =>
    (List.zip inc1 inc2).foldl (fun a ((_, pv), (_, mv)) => v pv mv a) acc
  | _, _ => acc

def validateAbiTransformWithReason (mm : MathMode) (cfg : AbiInputConfig)
    (preIr midIr : IrModule) (aw : AbiWitness) : Except String Unit :=
  let _ := mm
  if preIr.blocks.isEmpty || midIr.blocks.isEmpty then .error "empty ir module in abi trace"
  else if preIr.isVs != cfg.isVs || midIr.isVs != cfg.isVs then .error "abi stage mismatch"
  else if preIr.blocks.size != midIr.blocks.size then .error "abi block count mismatch"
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
    -- Declaration consistency between preIr, midIr, and cfg (`F26`).
    checkAbiDeclsConsistent cfg preIr midIr
    -- Block bijection and terminator preservation.
    for b in List.range midIr.blocks.size do
      if aw.midToPreBlock[b]?.join != some b then
        throw s!"abi block mapping must be identity at block {b}"
      match preIr.blocks[b]?, midIr.blocks[b]? with
      | some pbb, some mbb =>
        if pbb.id != b || mbb.id != b then throw s!"abi block id mismatch at {b}"
        if !abiCheckTermMatch cfg preIr aw pbb.term mbb.term then
          throw s!"abi terminator mismatch at block {b}"
      | _, _ => throw s!"missing block {b} in abi check"
    -- Full SSA well-formedness & dominance on preIr and midIr (`F26`/`F27`).
    checkIrSsaWellFormed "pre" preIr
    checkIrSsaWellFormed "mid" midIr
    let preInstToBlock := buildInstToBlock preIr
    let midInstToBlock := buildInstToBlock midIr
    -- Injectivity of midToPreVal and coverage of live pre-ABI instructions.
    let mut preSeen : Array Bool := Array.replicate preIr.insts.size false
    for mi in List.range midIr.insts.size do
      match aw.midToPreVal[mi]?.join with
      | none => pure ()
      | some preId =>
        if preId >= preIr.insts.size then
          throw s!"midToPreVal[{mi}] = {preId} out of bounds"
        if preSeen[preId]?.getD false then
          throw s!"duplicate midToPreVal target {preId} at mid inst {mi}"
        preSeen := preSeen.set! preId true
    for pb in List.range preIr.blocks.size do
      if let some pbb := preIr.blocks[pb]? then
        for preId in pbb.insts do
          if let some pInst := preIr.insts[preId]? then
            if !pInst.dead && !(preSeen[preId]?.getD false) then
              throw s!"live pre-ABI inst {preId} missing from midToPreVal"
    -- Verify mapped payload preservation, exact 5-site kill allowlist, and synthesized ban.
    let mut rewrittenSamples : List (Nat × Nat) := []
    for b in List.range midIr.blocks.size do
      match preIr.blocks[b]?, midIr.blocks[b]? with
      | some pbb, some mbb =>
        match pbb.term, mbb.term with
        | .condBr c1 _ _, .condBr c2 _ _ =>
          rewrittenSamples := collectUnmappedPair preIr aw c1 c2 rewrittenSamples
        | _, _ => pure ()
      | _, _ => pure ()
    for mi in List.range midIr.insts.size do
      match aw.midToPreVal[mi]?.join, midIr.insts[mi]? with
      | none, some mInst =>
        if !mInst.dead then
          match midInstToBlock[mi]?.join with
          | some mb =>
            let isRet := (midIr.blocks[mb]?.map (·.term == .ret)).getD false
            match mInst.payload with
            | .discard _ =>
              if !isAllowedAlphaTestDiscard cfg midIr isRet mInst.payload then
                throw s!"unauthorized synthesized discard at mid inst {mi} in block {mb}"
            | pay =>
              if isForbiddenSynthesizedPayload isRet pay then
                throw s!"forbidden synthesized instruction at mid inst {mi} in block {mb}"
          | none => pure ()
      | none, none => throw s!"missing mid inst {mi}"
      | some preId, some mInst =>
        match preIr.insts[preId]? with
        | none => throw s!"midToPreVal[{mi}] = {preId} out of bounds"
        | some pInst =>
          if !pInst.dead then
            if mInst.dead then
              let isRet :=
                match preInstToBlock[preId]?.join with
                | some pb => (preIr.blocks[pb]?.map (·.term == .ret)).getD false
                | none => false
              if !isKilledAllowlistedPreInst cfg preIr isRet pInst then
                throw s!"disallowed kill of pre-ABI inst {preId} at mid inst {mi}"
            else
              if midInstToBlock[mi]?.join != preInstToBlock[preId]?.join then
                throw s!"abi block move at mid inst {mi} (pre {preId})"
              if mInst.ty != pInst.ty then
                throw s!"abi type mismatch at mid inst {mi} (pre {preId})"
              if !abiPayloadMatches cfg preIr aw pInst.payload mInst.payload then
                throw s!"abi payload mismatch at mid inst {mi} (pre {preId})"
              rewrittenSamples := collectPayloadSamplePairs preIr aw pInst.payload mInst.payload rewrittenSamples
      | some _, none => throw s!"missing mid inst {mi}"
    -- Validate every rewritten SampleTex replacement (`F26`).
    let mut replacedMidToPre : Array (Option Nat) := Array.replicate midIr.insts.size none
    for (preId, midRef) in rewrittenSamples do
      checkRewrittenSampleTex cfg preIr midIr aw preId midRef
      if midRef < replacedMidToPre.size then
        replacedMidToPre := replacedMidToPre.set! midRef (some preId)
    -- Validate epilogue StoreOutput provenance in returning blocks (`F26`).
    for b in List.range midIr.blocks.size do
      match preIr.blocks[b]?, midIr.blocks[b]? with
      | some pbb, some mbb =>
        if pbb.term == .ret then
          let killedOutVals : List (Nat × Nat) := pbb.insts.filterMap fun pId =>
            match preIr.insts[pId]? with
            | some pi =>
              if pi.dead then none
              else match pi.payload with
                | .storeOutput oid pVal =>
                  let surviving := (List.range midIr.insts.size).any fun mi =>
                    aw.midToPreVal[mi]?.join == some pId &&
                    (midIr.insts[mi]?.map (!·.dead)).getD false
                  if surviving then none else some (oid, pVal)
                | _ => none
            | none => none
          let allowedRoots := (killedOutVals.map (·.2)).foldl
            (fun a pVal => expandAllowedPreRoots cfg preIr 8 pVal a) []
          let synthOuts : List (Nat × Nat) := mbb.insts.filterMap fun mi =>
            match midIr.insts[mi]? with
            | some mInst =>
              if mInst.dead || (aw.midToPreVal[mi]?.join).isSome then none
              else match mInst.payload with
                | .storeOutput oid mVal => some (oid, mVal)
                | _ => none
            | none => none
          if !killedOutVals.isEmpty then
            for (oid, mVal) in synthOuts do
              let roots := collectSynthConePreRoots midIr aw replacedMidToPre 64 mVal []
              for r in roots do
                if !allowedRoots.contains r then
                  throw s!"abi epilogue StoreOutput oid={oid} reads unrelated pre-ABI value {r}"
            for (pOid, pVal) in killedOutVals do
              let pOut := preIr.outputs[pOid]?
              let hasSem := (pOut.map (·.semTag != 0)).getD false
              let required :=
                match pOut with
                | some po =>
                  if po.semTag != 0 then
                    (cfg.isVs && po.semTag == 1 && po.semIdx == 0) ||
                    (!cfg.isVs &&
                      ((po.semTag == 2 && po.semIdx < cfg.colorOutputCount) ||
                       (po.semTag == 3 && po.semIdx == 0 && cfg.writesDepth)))
                  else
                    (cfg.isVs && pOid == 0) || (!cfg.isVs && pOid < cfg.colorOutputCount)
                | none =>
                  (cfg.isVs && pOid == 0) || (!cfg.isVs && pOid < cfg.colorOutputCount)
              if required then
                let pValRewritten :=
                  match preIr.insts[pVal]? with
                  | some pi => isKilledAllowlistedValuePreInst cfg preIr pi
                  | none => false
                let pValLeafInputRewritten :=
                  match preIr.insts[pVal]? with
                  | some pi =>
                    match pi.payload with
                    | .loadInput _ => isKilledAllowlistedValuePreInst cfg preIr pi
                    | _ => false
                  | none => false
                let pAllowed := expandAllowedPreRoots cfg preIr 8 pVal []
                let covered := synthOuts.any fun (mOid, mVal) =>
                  let targetMatches :=
                    if hasSem then
                      match pOut, midIr.outputs[mOid]? with
                      | some po, some mo =>
                        if mo.semTag != 0 then mo.semTag == po.semTag && mo.semIdx == po.semIdx
                        else mOid == pOid
                      | _, _ => false
                    else
                      mOid == pOid
                  if !targetMatches then false
                  else
                    let rs := collectSynthConePreRoots midIr aw replacedMidToPre 64 mVal []
                    rs.contains pVal ||
                      (pValLeafInputRewritten && synthConeReadsRewrittenLeafInput cfg midIr 64 mVal) ||
                      (pValRewritten && (pAllowed.isEmpty || rs.any (pAllowed.contains ·)))
                if !covered then
                  throw s!"abi epilogue missing required provenance for StoreOutput oid={pOid} preVal={pVal}"
      | _, _ => pure ()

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

theorem validateAbiTransform_checks_hold (mm : MathMode) (cfg : AbiInputConfig)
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
  have ⟨_, hOk⟩ := hIf _ _ _ hOk
  have ⟨hS, hOk⟩ := hIf _ _ _ hOk
  have ⟨hA, hOk⟩ := hIf _ _ _ hOk
  have ⟨hH, hOk⟩ := hIf _ _ _ hOk
  have ⟨hV, hOk⟩ := hIf _ _ _ hOk
  have ⟨hP, _⟩ := hIf _ _ _ hOk
  exact ⟨hTrue _ hS, hTrue _ hA, hTrue _ hH, hTrue _ hV, hTrue _ hP⟩

theorem validateRuntimeAbi_checks_hold (mm : MathMode) (cfg : AbiInputConfig)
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
