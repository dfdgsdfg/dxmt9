import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.AirLang
import Dxmt9AirValidator.Parser
import Dxmt9AirValidator.Validator
import Dxmt9MslValidator.AbiContract
import Dxmt9MslValidator.AbiValidator
import Dxmt9MslValidator.MslAbi
import Dxmt9MslValidator.MslLang
import Dxmt9MslValidator.Parser
import Dxmt9MslValidator.MslValidator
import Dxmt9MslValidator.OptValidator
import Dxmt9D3dbcValidator.D3dbcDecode
import Dxmt9D3dbcValidator.LowerValidator
import Dxmt9TbdrValidator.TbdrLang
import Dxmt9TbdrValidator.LoweringLang
import Dxmt9TbdrValidator.LoweringValidator
import Dxmt9TbdrValidator.PsCoordValidator
import Dxmt9TbdrValidator.FusionValidator

/-!
# Shader ↔ TBDR Cross-Domain Contract Types (`Dxmt9CrossValidator.CrossLang`)

Pure Lean 4 data types linking:
- `Dxmt9D3dbcValidator` (raw D3DBC decode & lowering)
- `Dxmt9AirValidator` (SSA IR ↔ Direct AIR)
- `Dxmt9MslValidator` (SSA IR ↔ Runtime ABI ↔ MSL)
- `Dxmt9TbdrValidator` (PS tile coord, multi-subpass fusion, Metal 4 lowering)
-/

namespace Dxmt9CrossValidator

open Dxmt9AirValidator
open Dxmt9MslValidator
open Dxmt9D3dbcValidator
open Dxmt9TbdrValidator

/-- Claimed shader usage summary consumed by TBDR pass planning and draw lowering. -/
structure ShaderUsageClaim where
  isVs : Bool := false
  samplerMask : Nat := 0
  psUsesDiscard : Bool := false
  psWritesDepth : Bool := false
  psWrittenColorMask : Nat := 0
  vsIsDirectNdcPassThrough : Bool := false
  vsPosTransformKind : Nat := 0
  vsPosConstRegs : List Nat := [0, 0, 0, 0]
  vsPassthroughTexcoord : List Int := [-1, -1, -1, -1, -1, -1, -1, -1]
  fusedTilePairs : List (Nat × Nat) := []
  fragmentlessDepthOnly : Bool := false
  deriving Repr, DecidableEq, BEq, Inhabited

/-- TBDR draw / subpass context active when the shader is bound. -/
structure TbdrDrawCrossContext where
  colorWriteMask : Nat := 0
  fullOverColorMask : Nat := 0
  fullOverDepth : Bool := false
  physColorCount : Nat := 0
  logToPhys : List Nat := [255, 255, 255, 255, 255, 255, 255, 255]
  tileReadPhys : List Nat := []
  boundSampledTexMask : Nat := 0
  extSampledMask : Nat := 0
  hasDepthOrStencil : Bool := false
  deriving Repr, DecidableEq, BEq, Inhabited

/-- Cross-domain proof bundle linking all available shader and TBDR artifacts
    for one draw / subpass binding. -/
structure CrossBundle where
  requiredSections : List String := []
  usageClaim : ShaderUsageClaim := {}
  tbdrCtx : TbdrDrawCrossContext := {}
  drawOpId : Option Nat := none
  subpassIdx : Option Nat := none
  serialIr : Option IrModule := none
  d3dbcTrace : Option LowerTrace := none
  optTrace : Option ParsedOptTrace := none
  abiTrace : Option ParsedAbiTrace := none
  airTrace : Option ParsedTrace := none
  mslTrace : Option ParsedMslTrace := none
  loweringTrace : Option LoweringTrace := none
  psCoordTrace : Option PsCoordTrace := none
  fusionTrace : Option FusionTrace := none
  deriving Inhabited

def pairListEqSet (a b : List (Nat × Nat)) : Bool :=
  a.all (fun p => b.contains p) && b.all (fun p => a.contains p)

def irSamplerBit (isVs : Bool) (idx : Nat) : Nat :=
  if isVs then (if idx < 4 then 1 <<< (16 + idx) else 0)
  else (if idx < 16 then 1 <<< idx else 0)

def irFusedTilePairs (m : IrModule) : List (Nat × Nat) :=
  m.samplers.toList.filterMap fun sd =>
    match sd.fusedTileSlot with
    | some slot => some (sd.index, slot)
    | none => none

/-- Semantic 1:1 tile-read contract between serial texture sampling and fused
    on-chip tile-memory `[[color(k)]]` input reads. -/
def TileSample1To1Contract (O : ExtOracle) (env : RuntimeEnv)
    (fusedPairs : List (Nat × Nat)) : Prop :=
  ∀ s k req, (s, k) ∈ fusedPairs →
    req.samplerIdx = s →
    req.texType = .twoD →
    req.isDepth = false →
    req.isShadow = false →
    req.isHalf = false →
    req.kind ≠ .fetch4 →
    O.sampleTex req = env.tileColor k

def eqB {α : Type} [DecidableEq α] (a b : α) : Bool :=
  decide (a = b)

/-- Checks that `sdS` and `sdF` agree on everything except an allowed
    `none -> some k` tile-input specialization listed in `fusedPairs`. -/
def irFusedSamplerCompat (fusedPairs : List (Nat × Nat)) (sdS sdF : IrSamplerInfo) : Bool :=
  eqB sdS.index sdF.index &&
  eqB sdS.texType sdF.texType &&
  eqB sdS.isDepth sdF.isDepth &&
  eqB sdS.isShadow sdF.isShadow &&
  eqB sdS.isHalf sdF.isHalf &&
  (eqB sdS.fusedTileSlot sdF.fusedTileSlot ||
    match sdS.fusedTileSlot, sdF.fusedTileSlot with
    | none, some k =>
      fusedPairs.contains (sdS.index, k) &&
      eqB sdS.texType .twoD && !sdS.isDepth && !sdS.isShadow && !sdS.isHalf
    | _, _ => false)

def irFusedSamplersCompatible (fusedPairs : List (Nat × Nat))
    (sArr fArr : Array IrSamplerInfo) : Bool :=
  eqB sArr.size fArr.size &&
  (List.range sArr.size).all fun i =>
    match sArr[i]?, fArr[i]? with
    | some sdS, some sdF => irFusedSamplerCompat fusedPairs sdS sdF
    | _, _ => false

/-- Ensures no live instruction samples a newly fused tile sampler with `fetch4`
    or `float16` output scalar (where `evalIrSampleVal` differs between serial and fused). -/
def irFusedInstsCompatible (sIr fIr : IrModule) : Bool :=
  eqB sIr.insts fIr.insts &&
  sIr.insts.toList.all fun inst =>
    if inst.dead then true
    else match inst.payload with
      | .sampleTex sid kind _ _ _ _ _ _ ap bd =>
        if ap || bd.isSome then false
        else match sIr.samplers[sid]?, fIr.samplers[sid]? with
          | some sdS, some sdF =>
            if eqB sdS.fusedTileSlot sdF.fusedTileSlot then true
            else !eqB kind .fetch4 && !eqB inst.ty.scalar .float16
          | _, _ => false
      | _ => true

/-- Returns `false` only for side-effecting payloads (`storeScratch`, `discard`, `storeOutput`). -/
def isPureValuePayload : IrPayload → Bool
  | .storeScratch _ _ _ _ | .discard _ | .storeOutput _ _ => false
  | _ => true

def remapVal (f2s : Array (Option Nat)) (fId : Nat) : Option Nat :=
  match f2s[fId]? with
  | some (some sId) => some sId
  | _ => none

def optValMatches (f2s : Array (Option Nat)) : Option Nat → Option Nat → Bool
  | none, none => true
  | some sId, some fId => eqB (remapVal f2s fId) (some sId)
  | _, _ => false

def phiIncomingMatches (f2s : Array (Option Nat)) :
    List (Nat × Nat) → List (Nat × Nat) → Bool
  | [], [] => true
  | (sb, sv) :: sRest, (fb, fv) :: fRest =>
    eqB sb fb && eqB (remapVal f2s fv) (some sv) && phiIncomingMatches f2s sRest fRest
  | _, _ => false

def payloadFusedMatch (f2s : Array (Option Nat)) (sPay fPay : IrPayload) : Bool :=
  match sPay, fPay with
  | .constFloat a, .constFloat b => eqB a b
  | .constFloat4 a0 a1 a2 a3, .constFloat4 b0 b1 b2 b3 =>
    eqB a0 b0 && eqB a1 b1 && eqB a2 b2 && eqB a3 b3
  | .constInt a, .constInt b => eqB a b
  | .constUInt a, .constUInt b => eqB a b
  | .constBool a, .constBool b => eqB a b
  | .loadInput a, .loadInput b => eqB a b
  | .loadConstFloat sI sR, .loadConstFloat fI fR =>
    eqB sI fI && optValMatches f2s sR fR
  | .loadConstInt a, .loadConstInt b => eqB a b
  | .loadConstBool a, .loadConstBool b => eqB a b
  | .loadScratch sS sI, .loadScratch fS fI =>
    eqB sS fS && eqB (remapVal f2s fI) (some sI)
  | .storeScratch sS sI sV sM, .storeScratch fS fI fV fM =>
    eqB sS fS && eqB (remapVal f2s fI) (some sI) &&
    eqB (remapVal f2s fV) (some sV) && eqB sM fM
  | .unaryOp sO sX, .unaryOp fO fX =>
    eqB sO fO && eqB (remapVal f2s fX) (some sX)
  | .binaryOp sO sL sR, .binaryOp fO fL fR =>
    eqB sO fO && eqB (remapVal f2s fL) (some sL) && eqB (remapVal f2s fR) (some sR)
  | .ternaryOp sO sA sB sC, .ternaryOp fO fA fB fC =>
    eqB sO fO && eqB (remapVal f2s fA) (some sA) &&
    eqB (remapVal f2s fB) (some sB) && eqB (remapVal f2s fC) (some sC)
  | .swizzle sX s0 s1 s2 s3 sN, .swizzle fX f0 f1 f2 f3 fN =>
    eqB (remapVal f2s fX) (some sX) && eqB s0 f0 && eqB s1 f1 &&
    eqB s2 f2 && eqB s3 f3 && eqB sN fN
  | .extractLane sX sL, .extractLane fX fL =>
    eqB (remapVal f2s fX) (some sX) && eqB sL fL
  | .constructVec s0 s1 s2 s3 sN, .constructVec f0 f1 f2 f3 fN =>
    eqB sN fN &&
    (fN == 0 || eqB (remapVal f2s f0) (some s0)) &&
    (fN <= 1 || eqB (remapVal f2s f1) (some s1)) &&
    (fN <= 2 || eqB (remapVal f2s f2) (some s2)) &&
    (fN <= 3 || eqB (remapVal f2s f3) (some s3))
  | .writeMaskMerge sB sV sM, .writeMaskMerge fB fV fM =>
    eqB (remapVal f2s fB) (some sB) && eqB (remapVal f2s fV) (some sV) && eqB sM fM
  | .sampleTex sSid sK sC sB sDx sDy sP sFl sAp sBd,
    .sampleTex fSid fK fC fB fDx fDy fP fFl fAp fBd =>
    eqB sSid fSid && eqB sK fK && eqB (remapVal f2s fC) (some sC) &&
    optValMatches f2s sB fB && optValMatches f2s sDx fDx && optValMatches f2s sDy fDy &&
    eqB sP fP && eqB sFl fFl && eqB sAp fAp && optValMatches f2s sBd fBd
  | .discard sC, .discard fC => optValMatches f2s sC fC
  | .storeOutput sO sV, .storeOutput fO fV =>
    eqB sO fO && eqB (remapVal f2s fV) (some sV)
  | .loadRuntimeUniform sS sF sI, .loadRuntimeUniform fS fF fI =>
    eqB sS fS && eqB sF fF && eqB sI fI
  | .loadFunctionConstant a, .loadFunctionConstant b => eqB a b
  | .loadVertexStream s0 s1 s2 s3 s4, .loadVertexStream f0 f1 f2 f3 f4 =>
    eqB s0 f0 && eqB s1 f1 && eqB s2 f2 && eqB s3 f3 && eqB s4 f4
  | .phi sInc, .phi fInc => phiIncomingMatches f2s sInc fInc
  | _, _ => false

def isCanonicalFusedSample (fusedPairs : List (Nat × Nat))
    (sSamplers fSamplers : Array IrSamplerInfo) (sTy fTy : ValueType)
    (sPay fPay : IrPayload) : Bool :=
  match sPay, fPay with
  | .sampleTex sidS kindS _ _ _ _ _ _ _ _, .sampleTex sidF kindF _ _ _ _ _ _ _ _ =>
    eqB sidS sidF &&
    match sSamplers[sidS]?, fSamplers[sidF]? with
    | some sdS, some sdF =>
      match sdS.fusedTileSlot, sdF.fusedTileSlot with
      | none, some k =>
        fusedPairs.contains (sdS.index, k) &&
        !eqB kindS .fetch4 && !eqB kindF .fetch4 &&
        !eqB sTy.scalar .float16 && !eqB fTy.scalar .float16
      | _, _ => false
    | _, _ => false
  | _, _ => false

def instFusedEquiv (fusedPairs : List (Nat × Nat))
    (sSamplers fSamplers : Array IrSamplerInfo) (f2s : Array (Option Nat))
    (sInst fInst : IrInst) : Bool :=
  eqB sInst.ty fInst.ty && eqB sInst.dead fInst.dead &&
  if fInst.dead then true
  else
    (payloadFusedMatch f2s sInst.payload fInst.payload &&
      match fInst.payload with
      | .sampleTex sid _ _ _ _ _ _ _ _ _ =>
        match sSamplers[sid]?, fSamplers[sid]? with
        | some sdS, some sdF => eqB sdS.fusedTileSlot sdF.fusedTileSlot
        | _, _ => false
      | _ => true) ||
    isCanonicalFusedSample fusedPairs sSamplers fSamplers sInst.ty fInst.ty
      sInst.payload fInst.payload

def verifyBlockInsts (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (f2s : Array (Option Nat)) : List Nat → List Nat → Bool
  | [], [] => true
  | sIdx :: sRest, fIdx :: fRest =>
    match sIr.insts[sIdx]?, fIr.insts[fIdx]? with
    | some sInst, some fInst =>
      if eqB (remapVal f2s fIdx) (some sIdx) then
        eqB sInst.result sIdx && eqB fInst.result fIdx &&
        instFusedEquiv fusedPairs sIr.samplers fIr.samplers f2s sInst fInst &&
        verifyBlockInsts sIr fIr fusedPairs f2s sRest fRest
      else
        (sInst.dead || (isPureValuePayload sInst.payload && !(f2s.toList.contains (some sInst.result)))) &&
        verifyBlockInsts sIr fIr fusedPairs f2s sRest (fIdx :: fRest)
    | _, _ => false
  | sIdx :: sRest, [] =>
    match sIr.insts[sIdx]? with
    | some sInst =>
      (sInst.dead || (isPureValuePayload sInst.payload && !(f2s.toList.contains (some sInst.result)))) &&
      verifyBlockInsts sIr fIr fusedPairs f2s sRest []
    | none => false
  | [], _ :: _ => false

def verifyTerm (f2s : Array (Option Nat)) : IrTerm → IrTerm → Bool
  | .ret, .ret => true
  | .br tS, .br tF => eqB tS tF
  | .condBr cS tS eS, .condBr cF tF eF =>
    eqB (remapVal f2s cF) (some cS) && eqB tS tF && eqB eS eF
  | _, _ => false

def verifyFusedMap (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat))
    (f2s : Array (Option Nat)) : Bool :=
  eqB f2s.size fIr.insts.size &&
  eqB sIr.blocks.size fIr.blocks.size &&
  listNodupB (f2s.toList.filterMap id) &&
  (List.range fIr.insts.size).all (fun fId =>
    match f2s[fId]? with
    | some (some sId) =>
      match sIr.insts[sId]?, fIr.insts[fId]? with
      | some sI, some fI => eqB sI.ty fI.ty && eqB sI.result sId && eqB fI.result fId
      | _, _ => false
    | _ => true) &&
  (List.range fIr.blocks.size).all (fun b =>
    match sIr.blocks[b]?, fIr.blocks[b]? with
    | some sBb, some fBb =>
      verifyBlockInsts sIr fIr fusedPairs f2s sBb.insts fBb.insts &&
      verifyTerm f2s sBb.term fBb.term
    | _, _ => false)

private def canTentativelyMatchPhi (sInst fInst : IrInst) : Bool :=
  match sInst.payload, fInst.payload with
  | .phi sInc, .phi fInc =>
    eqB sInst.ty fInst.ty && eqB sInst.dead fInst.dead &&
    eqB (sInc.map Prod.fst) (fInc.map Prod.fst)
  | _, _ => false

private def findBlockMap (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat)) :
    Array (Option Nat) → List Nat → List Nat → Option (Array (Option Nat))
  | f2s, [], [] => some f2s
  | f2s, sIdx :: sRest, fIdx :: fRest =>
    match sIr.insts[sIdx]?, fIr.insts[fIdx]? with
    | some sInst, some fInst =>
      if instFusedEquiv fusedPairs sIr.samplers fIr.samplers f2s sInst fInst ||
         canTentativelyMatchPhi sInst fInst then
        if fIdx < f2s.size then
          findBlockMap sIr fIr fusedPairs (f2s.set! fIdx (some sIdx)) sRest fRest
        else none
      else if sInst.dead || isPureValuePayload sInst.payload then
        findBlockMap sIr fIr fusedPairs f2s sRest (fIdx :: fRest)
      else none
    | _, _ => none
  | f2s, sIdx :: sRest, [] =>
    match sIr.insts[sIdx]? with
    | some sInst =>
      if sInst.dead || isPureValuePayload sInst.payload then
        findBlockMap sIr fIr fusedPairs f2s sRest []
      else none
    | none => none
  | _, [], _ :: _ => none

/-- Untrusted witness finder producing a candidate `fId -> sId` map; soundness
    comes exclusively from `verifyFusedMap`. -/
def findFusedMap (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat)) :
    Option (Array (Option Nat)) :=
  if eqB sIr.blocks fIr.blocks && eqB sIr.insts.size fIr.insts.size then
    let idMap := ((List.range fIr.insts.size).map some).toArray
    if verifyFusedMap sIr fIr fusedPairs idMap then some idMap else none
  else if !eqB sIr.blocks.size fIr.blocks.size then
    none
  else
    let init := Array.replicate fIr.insts.size (none : Option Nat)
    (List.range fIr.blocks.size).foldlM (fun f2s b =>
      match sIr.blocks[b]?, fIr.blocks[b]? with
      | some sBb, some fBb => findBlockMap sIr fIr fusedPairs f2s sBb.insts fBb.insts
      | _, _ => none) init

def irFusedReplacementValid (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat)) : Bool :=
  eqB sIr.isVs fIr.isVs &&
  eqB sIr.major fIr.major &&
  eqB sIr.minor fIr.minor &&
  eqB sIr.inputs fIr.inputs &&
  eqB sIr.outputs fIr.outputs &&
  eqB sIr.scratchCounts fIr.scratchCounts &&
  eqB sIr.defFloats fIr.defFloats &&
  eqB sIr.extraVsPosField fIr.extraVsPosField &&
  eqB sIr.extraFsColorField fIr.extraFsColorField &&
  eqB sIr.outFieldCount fIr.outFieldCount &&
  eqB sIr.maxConstIdx fIr.maxConstIdx &&
  eqB sIr.hasRuntimeConstWrites fIr.hasRuntimeConstWrites &&
  eqB sIr.useDirectBanks fIr.useDirectBanks &&
  eqB sIr.useCompactInt fIr.useCompactInt &&
  eqB sIr.isRawBufferPull fIr.isRawBufferPull &&
  eqB sIr.vertexDefaultStride fIr.vertexDefaultStride &&
  eqB sIr.vertexStreamStrides fIr.vertexStreamStrides &&
  irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers &&
  match findFusedMap sIr fIr fusedPairs with
  | none => false
  | some f2s => verifyFusedMap sIr fIr fusedPairs f2s

end Dxmt9CrossValidator