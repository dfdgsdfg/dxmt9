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
  | .sampleTex _ _ _ _ _ _ _ _ _ _ => !cfg.isVs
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

private def checkMidIrIntraBlockSsa (midIr : IrModule) : Except String Unit := do
  let mut instToBlock : Array (Option Nat) := Array.replicate midIr.insts.size none
  let mut instPos : Array (Option Nat) := Array.replicate midIr.insts.size none
  for b in List.range midIr.blocks.size do
    match midIr.blocks[b]? with
    | none => throw s!"missing mid block {b}"
    | some bb =>
      if bb.id != b then throw s!"mid block id mismatch at {b}"
      let mut seenNonPhi := false
      let mut pos := 0
      for idx in bb.insts do
        match midIr.insts[idx]? with
        | none => throw s!"mid block {b} inst {idx} out of bounds"
        | some inst =>
          if instToBlock[idx]?.join.isSome then
            throw s!"mid inst {idx} placed in multiple blocks"
          instToBlock := instToBlock.set! idx (some b)
          instPos := instPos.set! idx (some pos)
          if !inst.dead then
            match inst.payload with
            | .phi _ =>
              if seenNonPhi then throw s!"mid block {b} phi {idx} after non-phi"
            | _ => seenNonPhi := true
          pos := pos + 1
  for b in List.range midIr.blocks.size do
    match midIr.blocks[b]? with
    | none => pure ()
    | some bb =>
      let mut pos := 0
      for idx in bb.insts do
        if let some inst := midIr.insts[idx]? then
          if !inst.dead then
            for u in abiNonPhiOperands inst.payload do
              match midIr.insts[u]? with
              | none => throw s!"mid inst {idx} operand {u} out of bounds"
              | some uInst =>
                if uInst.dead then throw s!"mid inst {idx} references dead operand {u}"
                if instToBlock[u]?.join == some b then
                  match instPos[u]?.join with
                  | some up =>
                    if up >= pos then
                      throw s!"mid block {b} intra-block use-before-def: {idx} uses {u}"
                  | none => throw s!"mid block {b} missing pos for {u}"
        pos := pos + 1
      match bb.term with
      | .ret => pure ()
      | .br t =>
        if t >= midIr.blocks.size then throw s!"mid block {b} br target {t} out of bounds"
      | .condBr c t e =>
        if t >= midIr.blocks.size || e >= midIr.blocks.size then
          throw s!"mid block {b} condBr target out of bounds"
        match midIr.insts[c]? with
        | none => throw s!"mid block {b} condBr cond {c} out of bounds"
        | some cInst =>
          if cInst.dead then throw s!"mid block {b} condBr cond {c} is dead"

private def checkAbiTermMatch (cfg : AbiInputConfig) (preIr : IrModule)
    (aw : AbiWitness) (pTerm mTerm : IrTerm) : Bool :=
  match pTerm, mTerm with
  | .ret, .ret => true
  | .br t1, .br t2 => t1 == t2
  | .condBr c1 t1 e1, .condBr c2 t2 e2 =>
    t1 == t2 && e1 == e2 && abiValRefMatches cfg preIr aw c1 c2
  | _, _ => false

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
    -- Block bijection and terminator preservation.
    for b in List.range midIr.blocks.size do
      if aw.midToPreBlock[b]?.join != some b then
        throw s!"abi block mapping must be identity at block {b}"
      match preIr.blocks[b]?, midIr.blocks[b]? with
      | some pbb, some mbb =>
        if pbb.id != b || mbb.id != b then throw s!"abi block id mismatch at {b}"
        if !checkAbiTermMatch cfg preIr aw pbb.term mbb.term then
          throw s!"abi terminator mismatch at block {b}"
      | _, _ => throw s!"missing block {b} in abi check"
    -- Intra-block SSA well-formedness & def-before-use on midIr.
    checkMidIrIntraBlockSsa midIr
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
    for mi in List.range midIr.insts.size do
      match aw.midToPreVal[mi]?.join, midIr.insts[mi]? with
      | none, some mInst =>
        if !mInst.dead then
          match midInstToBlock[mi]?.join with
          | some mb =>
            let isRet := (midIr.blocks[mb]?.map (·.term == .ret)).getD false
            if isForbiddenSynthesizedPayload isRet mInst.payload then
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
