import Dxmt9CrossValidator.CrossLang
import Dxmt9AirValidator.BitcodeVerify
import Dxmt9Semantics.ApiConstants
import Dxmt9Semantics.D3dbcSemantics

/-!
# Shader ↔ TBDR Static Fact Extractors & Cross-Bundle Validator (`Dxmt9CrossValidator.ShaderUsageFacts`)

Independently extracts discard, depth-write, unconditional color-write,
sampler, VS passthrough, and `[[color(k)]]` tile-binding facts directly from
`IrModule`, `DecodedD3dbc`, `AirModule`, `MslAbiDecl`, and `LoweringTrace`,
and validates cross-domain agreement across all present artifacts.
-/

namespace Dxmt9CrossValidator

open Dxmt9AirValidator
open Dxmt9MslValidator
open Dxmt9D3dbcValidator hiding
  kD3DSIO_CALL kD3DSIO_CALLNZ kD3DSIO_LOOP kD3DSIO_RET kD3DSIO_ENDLOOP
  kD3DSIO_LABEL kD3DSIO_DCL kD3DSIO_REP kD3DSIO_ENDREP kD3DSIO_IF
  kD3DSIO_IFC kD3DSIO_ELSE kD3DSIO_ENDIF kD3DSIO_SETP kD3DSIO_BREAKP
  kD3DSIO_PHASE kD3DSIO_COMMENT kD3DSIO_END
open Dxmt9TbdrValidator
open Dxmt9Semantics.ApiConstants
open Dxmt9Semantics.D3dbc

-- ── Pure SSA IR Static Fact Extractors ───────────────────────────────────────

def irMayDiscard (m : IrModule) : Bool :=
  m.insts.toList.any fun inst =>
    !inst.dead && match inst.payload with
      | .discard _ => true
      | _ => false

def irOutputIsDepth (m : IrModule) (o : IrOutputInfo) : Bool :=
  !m.isVs && o.ty.scalar == .float32 && o.ty.lanes == 1

def irWritesDepth (m : IrModule) : Bool :=
  !m.isVs && m.insts.toList.any fun inst =>
    !inst.dead && match inst.payload with
      | .storeOutput outId _ =>
        match m.outputs[outId]? with
        | some o => irOutputIsDepth m o
        | none => false
      | _ => false

def irLiveExternalSamplerMask (m : IrModule) : Nat :=
  m.insts.toList.foldl (fun acc inst =>
    if inst.dead then acc
    else match inst.payload with
      | .sampleTex sid _ _ _ _ _ _ _ _ _ =>
        match m.samplers[sid]? with
        | some sd =>
          if sd.fusedTileSlot.isNone then acc ||| irSamplerBit m.isVs sd.index else acc
        | none => acc
      | _ => acc) 0

def irAllLiveSamplerMask (m : IrModule) : Nat :=
  m.insts.toList.foldl (fun acc inst =>
    if inst.dead then acc
    else match inst.payload with
      | .sampleTex sid _ _ _ _ _ _ _ _ _ =>
        match m.samplers[sid]? with
        | some sd => acc ||| irSamplerBit m.isVs sd.index
        | none => acc
      | _ => acc) 0

def irColorOutputCount (m : IrModule) : Nat :=
  m.outputs.toList.foldl (fun acc o =>
    if !m.isVs && o.ty.lanes == 4 && (o.ty.scalar == .float32 || o.ty.scalar == .float16) &&
       o.outFieldIdx < 4 then
      max acc (o.outFieldIdx + 1)
    else acc) 0

-- ── Pure D3DBC Static Fact Extractors (SSOT `Dxmt9Semantics.D3dbc`) ─────────

def d3dbcPsUsesDiscard (prog : DecodedD3dbc) : Bool :=
  !prog.isVs && prog.insts.toList.any (fun inst => inst.opcode == kD3DSIO_TEXKILL)

def d3dbcPsWritesDepth (prog : DecodedD3dbc) : Bool :=
  !prog.isVs && prog.insts.toList.any fun inst =>
    inst.opcode == kD3DSIO_TEXDEPTH || inst.opcode == kD3DSIO_TEXM3x2DEPTH ||
    (d3dbcOpcodeWritesFirstOperand inst.opcode &&
     match inst.operands[0]? with
     | some dstTok =>
       d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType dstTok.toNat) false == kRegKindDepthOut
     | none => false)

private def updateChanAt (xs : List Nat) (idx mask : Nat) : List Nat :=
  match idx with
  | 0 => [xs.getD 0 0 ||| mask, xs.getD 1 0, xs.getD 2 0, xs.getD 3 0]
  | 1 => [xs.getD 0 0, xs.getD 1 0 ||| mask, xs.getD 2 0, xs.getD 3 0]
  | 2 => [xs.getD 0 0, xs.getD 1 0, xs.getD 2 0 ||| mask, xs.getD 3 0]
  | 3 => [xs.getD 0 0, xs.getD 1 0, xs.getD 2 0, xs.getD 3 0 ||| mask]
  | _ => xs

private def isD3dbcBlockEnter (op : Nat) : Bool :=
  op == kD3DSIO_IF || op == kD3DSIO_IFC || op == kD3DSIO_LOOP ||
  op == kD3DSIO_REP || op == kD3DSIO_CALL || op == kD3DSIO_CALLNZ ||
  op == kDXMT9_INTERNAL_CALL_BEGIN

private def isD3dbcBlockExit (op : Nat) : Bool :=
  op == kD3DSIO_ENDIF || op == kD3DSIO_ENDLOOP || op == kD3DSIO_ENDREP ||
  op == kDXMT9_INTERNAL_CALL_END

private def isD3dbcEarlyExit (op : Nat) : Bool :=
  op == kD3DSIO_RET || op == kD3DSIO_BREAK || op == kD3DSIO_BREAKC || op == kD3DSIO_BREAKP ||
  op == kDXMT9_INTERNAL_CALL_RET

def d3dbcPsUncondFullColorMask (prog : DecodedD3dbc) : Nat :=
  if prog.isVs then 0
  else
    let (_, _, chans) := prog.insts.toList.foldl (fun (st : Nat × Bool × List Nat) (inst : D3dbcInst) =>
      let (cfDepth, stopped, ch) := st
      let cf' :=
        if isD3dbcBlockEnter inst.opcode then cfDepth + 1
        else if isD3dbcBlockExit inst.opcode then (if cfDepth > 0 then cfDepth - 1 else 0)
        else cfDepth
      let stopped' :=
        stopped || inst.opcode == kD3DSIO_LABEL || (cfDepth == 0 && isD3dbcEarlyExit inst.opcode)
      let ch' :=
        if !stopped && cfDepth == 0 && !inst.predicated && d3dbcOpcodeWritesFirstOperand inst.opcode then
          match inst.operands[0]? with
          | some dstTok =>
            let kind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType dstTok.toNat) false
            let idx := d3dbcDecodeRegisterIndex dstTok.toNat
            if prog.major <= 1 then
              if kind == kRegKindTemp && idx == 0 then
                updateChanAt ch 0 (d3dbcDecodeWriteMask dstTok.toNat &&& 0xf)
              else ch
            else if kind == kRegKindColorOut && idx < 4 then
              updateChanAt ch idx (d3dbcDecodeWriteMask dstTok.toNat &&& 0xf)
            else ch
          | none => ch
        else ch
      (cf', stopped', ch')) (0, false, [0, 0, 0, 0])
    if prog.major <= 1 then
      if chans.getD 0 0 == 0xf then 1 else 0
    else
      (List.range 4).foldl (fun acc c =>
        if chans.getD c 0 == 0xf then acc ||| (1 <<< c) else acc) 0

private def setIntAt (xs : List Int) (idx : Nat) (v : Int) : List Int :=
  (List.range xs.length).map fun i => if i == idx then v else xs.getD i (-1)

private def isD3dbcVsRejectCtrl (op : Nat) : Bool :=
  isD3dbcBlockEnter op || op == kD3DSIO_LABEL || op == kDXMT9_INTERNAL_CALL_END ||
  isD3dbcEarlyExit op

private def isD3dbcIgnoredMeta (op : Nat) : Bool :=
  op == kD3DSIO_COMMENT || op == kD3DSIO_PHASE || op == kD3DSIO_DEF ||
  op == kD3DSIO_DEFI || op == kD3DSIO_DEFB

private def isIdentitySwizzle4 (tok : Nat) : Bool :=
  d3dbcDecodeSwizzleLane tok 0 == 0 &&
  d3dbcDecodeSwizzleLane tok 1 == 1 &&
  d3dbcDecodeSwizzleLane tok 2 == 2 &&
  d3dbcDecodeSwizzleLane tok 3 == 3

private def isIdentitySwizzle2 (tok : Nat) : Bool :=
  d3dbcDecodeSwizzleLane tok 0 == 0 &&
  d3dbcDecodeSwizzleLane tok 1 == 1

structure VsPosTransform where
  kind : Nat := 0  -- 0=None, 1=DirectNdc, 2=ColMajorMat4, 3=RowMajorMat4, 4=DirectNdcW1, 5=RowMajorMat4W1
  constRegs : List Nat := [0, 0, 0, 0]
  deriving Repr, DecidableEq, BEq, Inhabited

private def kF32OneBits : Nat := 0x3f800000
private def kF32ZeroBits : Nat := 0x00000000

private structure TempColAcc where
  valid : Bool := false
  axisMask : Nat := 0
  regs : List Nat := [0, 0, 0, 0]
  deriving Repr, DecidableEq, Inhabited

private structure RowAcc where
  mask : Nat := 0
  usesW1 : Bool := false
  regs : List Nat := [0, 0, 0, 0]
  deriving Repr, DecidableEq, Inhabited

private structure VsPassAcc where
  inDclMask : Nat := 0
  inUsage : List Nat := List.replicate 16 0
  inUsageIdx : List Nat := List.replicate 16 0
  outSemantic : List Int := List.replicate 16 (-1)
  hasDef : List Nat := []
  defBits : List (Nat × List Nat) := []
  hasControlFlow : Bool := false
  hasIndexedInput : Bool := false
  hasSampler : Bool := false
  posTouched : Bool := false
  posXform : VsPosTransform := {}
  posRow : RowAcc := {}
  tempCol : List TempColAcc := List.replicate 32 {}
  tempRow : List RowAcc := List.replicate 32 {}
  tempIsPosW1 : List Bool := List.replicate 32 false
  passTc : List Int := List.replicate 8 (-1)

private def setNatAt16 (xs : List Nat) (idx v : Nat) : List Nat :=
  (List.range xs.length).map fun i => if i == idx then v else xs.getD i 0

private def setNatAt4 (xs : List Nat) (idx v : Nat) : List Nat :=
  (List.range 4).map fun i => if i == idx then v else xs.getD i 0

private def setTempColAt (xs : List TempColAcc) (idx : Nat) (v : TempColAcc) : List TempColAcc :=
  (List.range xs.length).map fun i => if i == idx then v else xs.getD i {}

private def setRowAccAt (xs : List RowAcc) (idx : Nat) (v : RowAcc) : List RowAcc :=
  (List.range xs.length).map fun i => if i == idx then v else xs.getD i {}

private def setBoolAt (xs : List Bool) (idx : Nat) (v : Bool) : List Bool :=
  (List.range xs.length).map fun i => if i == idx then v else xs.getD i false

private def isCleanPosInput (st : VsPassAcc) (inst : D3dbcInst) (opIdx : Nat) : Bool :=
  inst.relAddrTokens.getD opIdx 0 == 0 &&
  match inst.operands[opIdx]? with
  | some tok =>
    let sKind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType tok.toNat) true
    let sIdx := d3dbcDecodeRegisterIndex tok.toNat
    sKind == kRegKindInput && sIdx < 16 && hasBit st.inDclMask sIdx &&
    st.inUsage.getD sIdx 0 == kD3DDECLUSAGE_POSITION &&
    st.inUsageIdx.getD sIdx 0 == 0 &&
    d3dbcDecodeSourceModifier tok.toNat == 0
  | none => false

private def posInputAxisSplat? (st : VsPassAcc) (inst : D3dbcInst) (opIdx : Nat) : Option Nat :=
  if !isCleanPosInput st inst opIdx then none
  else match inst.operands[opIdx]? with
  | some tok =>
    let s0 := d3dbcDecodeSwizzleLane tok.toNat 0
    if s0 < 4 && d3dbcDecodeSwizzleLane tok.toNat 1 == s0 &&
       d3dbcDecodeSwizzleLane tok.toNat 2 == s0 &&
       d3dbcDecodeSwizzleLane tok.toNat 3 == s0 then some s0
    else none
  | none => none

private def isPosInputVec4 (st : VsPassAcc) (inst : D3dbcInst) (opIdx : Nat) : Bool :=
  isCleanPosInput st inst opIdx &&
  match inst.operands[opIdx]? with
  | some tok => isIdentitySwizzle4 tok.toNat
  | none => false

private def isPosInputXyz (st : VsPassAcc) (inst : D3dbcInst) (opIdx : Nat) : Bool :=
  isCleanPosInput st inst opIdx &&
  match inst.operands[opIdx]? with
  | some tok =>
    d3dbcDecodeSwizzleLane tok.toNat 0 == 0 &&
    d3dbcDecodeSwizzleLane tok.toNat 1 == 1 &&
    d3dbcDecodeSwizzleLane tok.toNat 2 == 2
  | none => false

private def defConstLaneBits? (st : VsPassAcc) (inst : D3dbcInst) (opIdx : Nat) :
    Option (List Nat) :=
  if inst.relAddrTokens.getD opIdx 0 != 0 then none
  else match inst.operands[opIdx]? with
  | some tok =>
    let sKind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType tok.toNat) true
    let sIdx := d3dbcDecodeRegisterIndex tok.toNat
    if sKind == kRegKindConstFloat && sIdx < 256 && d3dbcDecodeSourceModifier tok.toNat == 0 then
      match st.defBits.find? (fun p => p.1 == sIdx) with
      | some (_, vals) =>
        some [
          vals.getD (d3dbcDecodeSwizzleLane tok.toNat 0) 0,
          vals.getD (d3dbcDecodeSwizzleLane tok.toNat 1) 0,
          vals.getD (d3dbcDecodeSwizzleLane tok.toNat 2) 0,
          vals.getD (d3dbcDecodeSwizzleLane tok.toNat 3) 0
        ]
      | none => none
    else none
  | none => none

private def hostConstVec4? (st : VsPassAcc) (inst : D3dbcInst) (opIdx : Nat) : Option Nat :=
  if inst.relAddrTokens.getD opIdx 0 != 0 then none
  else match inst.operands[opIdx]? with
  | some tok =>
    let sKind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType tok.toNat) true
    let sIdx := d3dbcDecodeRegisterIndex tok.toNat
    if sKind == kRegKindConstFloat && sIdx < 256 && !(st.hasDef.contains sIdx) &&
       d3dbcDecodeSourceModifier tok.toNat == 0 && isIdentitySwizzle4 tok.toNat then
      some sIdx
    else none
  | none => none

private def tempVec4? (inst : D3dbcInst) (opIdx : Nat) : Option Nat :=
  if inst.relAddrTokens.getD opIdx 0 != 0 then none
  else match inst.operands[opIdx]? with
  | some tok =>
    let sKind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType tok.toNat) true
    let sIdx := d3dbcDecodeRegisterIndex tok.toNat
    if sKind == kRegKindTemp && sIdx < 32 &&
       d3dbcDecodeSourceModifier tok.toNat == 0 && isIdentitySwizzle4 tok.toNat then
      some sIdx
    else none
  | none => none

private def colTermPair? (st : VsPassAcc) (inst : D3dbcInst) (aIdx bIdx : Nat) :
    Option (Nat × Nat) :=
  match posInputAxisSplat? st inst aIdx, hostConstVec4? st inst bIdx with
  | some axis, some reg => some (axis, reg)
  | _, _ =>
    match hostConstVec4? st inst aIdx, posInputAxisSplat? st inst bIdx with
    | some reg, some axis => some (axis, reg)
    | _, _ => none

private def isPosW1Mad (st : VsPassAcc) (inst : D3dbcInst) : Bool :=
  inst.opcode == kD3DSIO_MAD && inst.operands.size >= 4 &&
  defConstLaneBits? st inst 3 == some [kF32ZeroBits, kF32ZeroBits, kF32ZeroBits, kF32OneBits] &&
  ((isPosInputXyz st inst 1 &&
      defConstLaneBits? st inst 2 == some [kF32OneBits, kF32OneBits, kF32OneBits, kF32ZeroBits]) ||
   (defConstLaneBits? st inst 1 == some [kF32OneBits, kF32OneBits, kF32OneBits, kF32ZeroBits] &&
      isPosInputXyz st inst 2))

private def isPosW1Source? (st : VsPassAcc) (inst : D3dbcInst) (opIdx : Nat) : Option Bool :=
  if isPosInputVec4 st inst opIdx then some false
  else match tempVec4? inst opIdx with
  | some srcT => if st.tempIsPosW1.getD srcT false then some true else none
  | none => none

private def rowTermPair? (st : VsPassAcc) (inst : D3dbcInst) (aIdx bIdx : Nat) :
    Option (Nat × Bool) :=
  match isPosW1Source? st inst aIdx, hostConstVec4? st inst bIdx with
  | some w1, some reg => some (reg, w1)
  | _, _ =>
    match hostConstVec4? st inst aIdx, isPosW1Source? st inst bIdx with
    | some reg, some w1 => some (reg, w1)
    | _, _ => none

private def singleLaneOfMask? (mask : Nat) : Option Nat :=
  match mask &&& 0xf with
  | 1 => some 0
  | 2 => some 1
  | 4 => some 2
  | 8 => some 3
  | _ => none

def d3dbcVsPosTransformFacts (prog : DecodedD3dbc) : VsPosTransform × List Int :=
  if !prog.isVs then ({}, List.replicate 8 (-1))
  else
    let acc := prog.insts.toList.foldl (fun (st : VsPassAcc) (inst : D3dbcInst) =>
      if inst.opcode == kD3DSIO_DCL then
        match inst.operands[0]?, inst.operands[1]? with
        | some semTok, some dstTok =>
          let kind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType dstTok.toNat) true
          let idx := d3dbcDecodeRegisterIndex dstTok.toNat
          let usage := semTok.toNat &&& 0xf
          let usageIdx := (semTok.toNat >>> 16) &&& 0xf
          if kind == kRegKindInput && idx < 16 then
            { st with
              inDclMask := st.inDclMask ||| (1 <<< idx)
              inUsage := setNatAt16 st.inUsage idx usage
              inUsageIdx := setNatAt16 st.inUsageIdx idx usageIdx }
          else if prog.major >= 3 && kind == kRegKindTexCoordOut && idx < 16 then
            if usage == kD3DDECLUSAGE_POSITION && usageIdx == 0 then
              { st with outSemantic := setIntAt st.outSemantic idx (-2) }
            else if usage == kD3DDECLUSAGE_TEXCOORD && usageIdx < 8 then
              { st with outSemantic := setIntAt st.outSemantic idx (usageIdx : Int) }
            else st
          else st
        | _, _ => st
      else if inst.opcode == kD3DSIO_DEF then
        match inst.operands[0]? with
        | some dstTok =>
          let dKind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType dstTok.toNat) true
          let dIdx := d3dbcDecodeRegisterIndex dstTok.toNat
          if dKind == kRegKindConstFloat && dIdx < 256 then
            let hasDef' := if st.hasDef.contains dIdx then st.hasDef else dIdx :: st.hasDef
            let defBits' :=
              if inst.operands.size >= 5 then
                (dIdx, [
                  (inst.operands.getD 1 0).toNat,
                  (inst.operands.getD 2 0).toNat,
                  (inst.operands.getD 3 0).toNat,
                  (inst.operands.getD 4 0).toNat
                ]) :: st.defBits
              else st.defBits
            { st with hasDef := hasDef', defBits := defBits' }
          else st
        | none => st
      else
        let cf' := st.hasControlFlow || inst.predicated || isD3dbcVsRejectCtrl inst.opcode
        let samp' := st.hasSampler || d3dbcIsTextureSampleOpcode inst.opcode
        if isD3dbcIgnoredMeta inst.opcode then
          { st with hasControlFlow := cf', hasSampler := samp' }
        else
          let firstSrc := if d3dbcOpcodeWritesFirstOperand inst.opcode then 1 else 0
          let idxIn' := st.hasIndexedInput || (List.range inst.operands.size).any fun i =>
            if i < firstSrc then false
            else match inst.operands[i]? with
              | some opTok =>
                let kind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType opTok.toNat) true
                let rel := inst.relAddrTokens.getD i 0
                kind == kRegKindInput && rel != 0
              | none => false
          let st1 := { st with hasControlFlow := cf', hasSampler := samp', hasIndexedInput := idxIn' }
          if d3dbcOpcodeWritesFirstOperand inst.opcode then
            match inst.operands[0]? with
            | none => st1
            | some dstTok =>
              let dKind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType dstTok.toNat) true
              let dIdx := d3dbcDecodeRegisterIndex dstTok.toNat
              let dMod := d3dbcDecodeDestModifier dstTok.toNat
              let wmask := d3dbcDecodeWriteMask dstTok.toNat &&& 0xf
              let isPosOut :=
                (dKind == kRegKindRastOut && dIdx == 0) ||
                (prog.major >= 3 && dKind == kRegKindTexCoordOut && dIdx < 16 &&
                 st1.outSemantic.getD dIdx (-1) == -2)
              let outTc : Int :=
                if prog.major < 3 && dKind == kRegKindTexCoordOut && dIdx < 8 then (dIdx : Int)
                else if prog.major >= 3 && dKind == kRegKindTexCoordOut && dIdx < 16 &&
                        st1.outSemantic.getD dIdx (-1) >= 0 then
                  st1.outSemantic.getD dIdx (-1)
                else -1
              let cleanDst := dMod == 0 && inst.relAddrTokens.getD 0 0 == 0 && !inst.predicated
              if dKind == kRegKindTemp && dIdx < 32 then
                let nextCol : TempColAcc :=
                  if !cleanDst || wmask != 0xf then {}
                  else if inst.opcode == kD3DSIO_MUL && inst.operands.size >= 3 then
                    match colTermPair? st1 inst 1 2 with
                    | some (axis, reg) =>
                      { valid := true, axisMask := 1 <<< axis, regs := setNatAt4 [0, 0, 0, 0] axis reg }
                    | none => {}
                  else if inst.opcode == kD3DSIO_MAD && inst.operands.size >= 4 then
                    match colTermPair? st1 inst 1 2, tempVec4? inst 3 with
                    | some (axis, reg), some srcT =>
                      let prev := st1.tempCol.getD srcT {}
                      if prev.valid && !hasBit prev.axisMask axis then
                        { valid := true, axisMask := prev.axisMask ||| (1 <<< axis),
                          regs := setNatAt4 prev.regs axis reg }
                      else {}
                    | _, _ => {}
                  else if inst.opcode == kD3DSIO_MOV && inst.operands.size >= 2 then
                    match tempVec4? inst 1 with
                    | some srcT => st1.tempCol.getD srcT {}
                    | none => {}
                  else {}
                let nextPosW1 : Bool :=
                  cleanDst && wmask == 0xf &&
                  (isPosW1Mad st1 inst ||
                    (inst.opcode == kD3DSIO_MOV &&
                      match tempVec4? inst 1 with
                      | some srcT => st1.tempIsPosW1.getD srcT false
                      | none => false))
                let nextRow : RowAcc :=
                  if !cleanDst then {}
                  else if inst.opcode == kD3DSIO_DP4 && inst.operands.size >= 3 then
                    match singleLaneOfMask? wmask, rowTermPair? st1 inst 1 2 with
                    | some lane, some (reg, w1) =>
                      let prev := st1.tempRow.getD dIdx {}
                      if !hasBit prev.mask lane && (prev.mask == 0 || prev.usesW1 == w1) then
                        { mask := prev.mask ||| (1 <<< lane),
                          usesW1 := w1,
                          regs := setNatAt4 prev.regs lane reg }
                      else {}
                    | _, _ => {}
                  else if inst.opcode == kD3DSIO_M4x4 && inst.operands.size >= 3 && wmask == 0xf then
                    match isPosW1Source? st1 inst 1, hostConstVec4? st1 inst 2 with
                    | some w1, some baseReg =>
                      if baseReg + 3 < 256 &&
                         !(st1.hasDef.contains (baseReg + 1)) &&
                         !(st1.hasDef.contains (baseReg + 2)) &&
                         !(st1.hasDef.contains (baseReg + 3)) then
                        { mask := 0xf, usesW1 := w1,
                          regs := [baseReg, baseReg + 1, baseReg + 2, baseReg + 3] }
                      else {}
                    | _, _ => {}
                  else if inst.opcode == kD3DSIO_MOV && inst.operands.size >= 2 && wmask == 0xf then
                    match tempVec4? inst 1 with
                    | some srcT => st1.tempRow.getD srcT {}
                    | none => {}
                  else {}
                { st1 with
                  tempCol := setTempColAt st1.tempCol dIdx nextCol
                  tempRow := setRowAccAt st1.tempRow dIdx nextRow
                  tempIsPosW1 := setBoolAt st1.tempIsPosW1 dIdx nextPosW1 }
              else if isPosOut then
                if !cleanDst then
                  { st1 with posTouched := true, posXform := {}, posRow := {} }
                else if inst.opcode == kD3DSIO_DP4 && inst.operands.size >= 3 &&
                        st1.posXform.kind == 0 then
                  match singleLaneOfMask? wmask, rowTermPair? st1 inst 1 2 with
                  | some lane, some (reg, w1) =>
                    if !hasBit st1.posRow.mask lane &&
                       (st1.posRow.mask == 0 || st1.posRow.usesW1 == w1) then
                      let nr : RowAcc := {
                        mask := st1.posRow.mask ||| (1 <<< lane),
                        usesW1 := w1,
                        regs := setNatAt4 st1.posRow.regs lane reg }
                      let xf : VsPosTransform :=
                        if nr.mask == 0xf then
                          { kind := if nr.usesW1 then 5 else 3, constRegs := nr.regs }
                        else {}
                      { st1 with posTouched := true, posRow := nr, posXform := xf }
                    else { st1 with posTouched := true, posXform := {}, posRow := {} }
                  | _, _ => { st1 with posTouched := true, posXform := {}, posRow := {} }
                else if !st1.posTouched && wmask == 0xf then
                  let xf : VsPosTransform :=
                    if inst.opcode == kD3DSIO_MOV && inst.operands.size >= 2 then
                      if isPosInputVec4 st1 inst 1 then { kind := 1, constRegs := [0, 0, 0, 0] }
                      else match tempVec4? inst 1 with
                        | some srcT =>
                          let c := st1.tempCol.getD srcT {}
                          let r := st1.tempRow.getD srcT {}
                          if st1.tempIsPosW1.getD srcT false then
                            { kind := 4, constRegs := [0, 0, 0, 0] }
                          else if c.valid && c.axisMask == 0xf then
                            { kind := 2, constRegs := c.regs }
                          else if r.mask == 0xf then
                            { kind := if r.usesW1 then 5 else 3, constRegs := r.regs }
                          else {}
                        | none => {}
                    else if inst.opcode == kD3DSIO_MAD && inst.operands.size >= 4 then
                      if isPosW1Mad st1 inst then { kind := 4, constRegs := [0, 0, 0, 0] }
                      else match colTermPair? st1 inst 1 2, tempVec4? inst 3 with
                      | some (axis, reg), some srcT =>
                        let prev := st1.tempCol.getD srcT {}
                        if prev.valid && !hasBit prev.axisMask axis &&
                           (prev.axisMask ||| (1 <<< axis)) == 0xf then
                          { kind := 2, constRegs := setNatAt4 prev.regs axis reg }
                        else {}
                      | _, _ => {}
                    else if inst.opcode == kD3DSIO_M4x4 && inst.operands.size >= 3 then
                      match isPosW1Source? st1 inst 1, hostConstVec4? st1 inst 2 with
                      | some w1, some baseReg =>
                        if baseReg + 3 < 256 &&
                           !(st1.hasDef.contains (baseReg + 1)) &&
                           !(st1.hasDef.contains (baseReg + 2)) &&
                           !(st1.hasDef.contains (baseReg + 3)) then
                          { kind := if w1 then 5 else 3,
                            constRegs := [baseReg, baseReg + 1, baseReg + 2, baseReg + 3] }
                        else {}
                      | _, _ => {}
                    else {}
                  { st1 with posTouched := true, posXform := xf, posRow := {} }
                else
                  { st1 with posTouched := true, posXform := {}, posRow := {} }
              else if outTc >= 0 && outTc < 8 && (wmask &&& 0x3) != 0 then
                let ot := outTc.toNat
                let nextVal : Int :=
                  if st1.passTc.getD ot (-1) == -1 && inst.opcode == kD3DSIO_MOV &&
                     inst.operands.size >= 2 &&
                     dMod == 0 &&
                     (wmask &&& 0x3) == 0x3 then
                    match inst.operands[1]? with
                    | some srcTok =>
                      let sKind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType srcTok.toNat) true
                      let sIdx := d3dbcDecodeRegisterIndex srcTok.toNat
                      let sUIdx := st1.inUsageIdx.getD sIdx 0
                      if sKind == kRegKindInput && sIdx < 16 && hasBit st1.inDclMask sIdx &&
                         st1.inUsage.getD sIdx 0 == kD3DDECLUSAGE_TEXCOORD && sUIdx < 8 &&
                         d3dbcDecodeSourceModifier srcTok.toNat == 0 &&
                         isIdentitySwizzle2 srcTok.toNat then
                        (sUIdx : Int)
                      else -2
                    | none => -2
                  else -2
                { st1 with passTc := setIntAt st1.passTc ot nextVal }
              else st1
          else st1) {}
    if !acc.hasControlFlow && !acc.hasIndexedInput && !acc.hasSampler && acc.posXform.kind != 0 then
      (acc.posXform, acc.passTc.map fun v => if v >= 0 then v else -1)
    else
      ({}, List.replicate 8 (-1))

def d3dbcVsPassthroughFacts (prog : DecodedD3dbc) : Bool × List Int :=
  let (xf, tc) := d3dbcVsPosTransformFacts prog
  (xf.kind == 1, tc)

-- ── Cross-Domain Tile Slot & Binding Checkers ────────────────────────────────

def airTileSlotsOf (params : Array AirParamRole) : List Nat :=
  params.toList.filterMap fun
    | .tileColor k => some k
    | _ => none

def checkAirTileBindings (air : AirModule) (pairs : List (Nat × Nat)) : Bool :=
  listNodupB (airTileSlotsOf air.params) &&
  pairs.all (fun (s, k) =>
    s < 16 && k < 8 &&
    air.params.toList.any (fun p => p == .tileColor k) &&
    !air.params.toList.any (fun
      | .texture idx _ _ _ _ => idx == s
      | _ => false)) &&
  air.params.toList.all (fun
    | .tileColor k => pairs.any (fun (_, k') => k' == k)
    | _ => true)

private def mslTileSlotsOf (params : Array MslParamBinding) : List Nat :=
  params.toList.filterMap fun
    | .tile _ k => some k
    | _ => none

def checkMslTileBindings (decl : MslAbiDecl) (pairs : List (Nat × Nat)) : Bool :=
  listNodupB (mslTileSlotsOf decl.params) &&
  pairs.all (fun (s, k) =>
    s < 16 && k < 8 && k >= decl.colorOutputCount &&
    decl.params.toList.any (fun
      | .tile s' k' => s' == s && k' == k
      | _ => false) &&
    !decl.params.toList.any (fun
      | .tex idx _ _ _ _ => idx == s
      | _ => false)) &&
  decl.params.toList.all (fun
    | .tile s k => pairs.contains (s, k)
    | _ => true)

def checkTbdrTileBindings (ctx : TbdrDrawCrossContext) (pairs : List (Nat × Nat)) : Bool :=
  pairs.all fun (s, k) =>
    if s >= 16 || k >= ctx.logToPhys.length then false
    else
      let p := getNatAt ctx.logToPhys k 255
      p < ctx.physColorCount &&
      ctx.tileReadPhys.contains p &&
      !(List.range 4).any (fun w => hasBit ctx.colorWriteMask w && getNatAt ctx.logToPhys w 255 == p) &&
      !hasBit ctx.extSampledMask s

structure ActiveLoweringDraw where
  physColorCount : Nat
  logToPhys : List Nat
  tileReadPhys : List Nat
  shaderTileInputs : Option (List (Nat × Nat))
  deriving Repr, DecidableEq, Inhabited

private def findMetal4DrawAux (opId : Nat) (openFlag : Bool) (nPhys : Nat)
    (lp tp : List Nat) : List Metal4Op → Option ActiveLoweringDraw
  | [] => none
  | .openPass cols _ initLp :: rest =>
    findMetal4DrawAux opId true cols.length initLp [] rest
  | .setSubpassMap lp' tp' :: rest =>
    findMetal4DrawAux opId openFlag nPhys lp' tp' rest
  | .closePass _ _ _ :: rest =>
    findMetal4DrawAux opId false 0 [] [] rest
  | .draw id _ _ _ _ _ _ _ _ _ _ _ sti :: rest =>
    if openFlag && id == opId then
      some { physColorCount := nPhys, logToPhys := lp, tileReadPhys := tp, shaderTileInputs := sti }
    else
      findMetal4DrawAux opId openFlag nPhys lp tp rest
  | _ :: rest =>
    findMetal4DrawAux opId openFlag nPhys lp tp rest

def findMetal4DrawAndState (tr : LoweringTrace) (opId : Nat) : Option ActiveLoweringDraw :=
  findMetal4DrawAux opId false 0 [] [] tr.metal4Ops

def findD3d9DrawById (tr : LoweringTrace) (opId : Nat) : Option (Option FullscreenWitness) :=
  match tr.d3d9Ops.find? (fun
    | .draw id _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ => id == opId
    | _ => false) with
  | some (.draw _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ fw) => some fw
  | _ => none

-- ── Master Executable Cross-Validator ────────────────────────────────────────

def primaryIrOf (b : CrossBundle) : Option IrModule :=
  match b.airTrace, b.mslTrace, b.abiTrace, b.d3dbcTrace with
  | some at', _, _, _ => some at'.preIr
  | none, some mt, _, _ => some mt.ir
  | none, none, some abt, _ => some abt.postIr
  | none, none, none, some dt => some dt.ir
  | none, none, none, none => none

def psCoordProof1To1Ok (pr : PsSamplerProofTrace) : Bool :=
  if !constIsValid pr.scaleU || !constIsValid pr.scaleV ||
     !constIsValid pr.biasU || !constIsValid pr.biasV then false
  else
    match pr.kind with
    | .disqualified => false
    | .texcoordXY | .texcoordZW =>
      pr.tcIndex < 8 &&
      (pr.scaleU.kind != .literal || ratEqWithin pr.scaleU.val { num := 1, den := 1 }) &&
      (pr.scaleV.kind != .literal || ratEqWithin pr.scaleV.val { num := 1, den := 1 }) &&
      (pr.biasU.kind != .literal || ratIsZero pr.biasU.val) &&
      (pr.biasV.kind != .literal || ratIsZero pr.biasV.val) &&
      (!pr.requiresProjWOne ||
        (constIsValid pr.projW &&
          (pr.projW.kind != .literal || ratEqWithin pr.projW.val { num := 1, den := 1 })))
    | .vpos =>
      (pr.scaleU.kind != .literal ||
        (ratIsPos pr.scaleU.val && pr.scaleU.val.num <= (pr.scaleU.val.den : Int))) &&
      (pr.scaleV.kind != .literal ||
        (ratIsPos pr.scaleV.val && pr.scaleV.val.num <= (pr.scaleV.val.den : Int))) &&
      (pr.biasU.kind != .literal || pr.scaleU.kind != .literal ||
        pr.biasU.val.num.natAbs * pr.scaleU.val.den <=
          pr.scaleU.val.num.natAbs * pr.biasU.val.den) &&
      (pr.biasV.kind != .literal || pr.scaleV.kind != .literal ||
        pr.biasV.val.num.natAbs * pr.scaleV.val.den <=
          pr.scaleV.val.num.natAbs * pr.biasV.val.den)

def checkSubValidators (b : CrossBundle) : Except String Unit :=
  match (match b.d3dbcTrace with
         | some dt => validateD3dbcToIrWithReason dt
         | none => .ok ()) with
  | .error e => .error e
  | .ok () =>
  match (match b.optTrace with
         | some ot => validateIrOptWithReason ot.mode ot.preIr ot.postIr ot.witness
         | none => .ok ()) with
  | .error e => .error e
  | .ok () =>
  match (match b.abiTrace with
         | some abt =>
           validateRuntimeAbiWithReason abt.mode abt.cfg abt.preIr abt.midIr abt.postIr
             abt.abi abt.abiWitness abt.optWitness
         | none => .ok ()) with
  | .error e => .error e
  | .ok () =>
  match (match b.airTrace with
         | some at' =>
           match validateIrToAirWithReason at'.mode at'.preIr at'.expIr at'.air at'.witness with
           | Except.error e => Except.error e
           | Except.ok () =>
             match at'.mtlbHex with
             | none => Except.error "cross: airTrace missing MTLB_HEX binary payload"
             | some hex =>
               match decodeHexBytes hex >>= fun bs =>
                   verifyMetallibMatchesTrace bs at'.mode at'.expIr at'.air with
               | Except.ok () => Except.ok ()
               | Except.error e => Except.error s!"cross: airTrace mtlb: {e}"
         | none => Except.ok ()) with
  | .error e => .error e
  | .ok () =>
  match (match b.mslTrace with
         | some mt => validateIrToMslWithReason mt.mode mt.ir mt.prog
         | none => .ok ()) with
  | .error e => .error e
  | .ok () =>
  match (match b.loweringTrace with
         | some lt => validateTbdrLoweringWithReason lt
         | none => .ok ()) with
  | .error e => .error e
  | .ok () =>
  match (match b.psCoordTrace with
         | some pct => validatePsCoordWithReason pct
         | none => .ok ()) with
  | .error e => .error e
  | .ok () =>
  match b.fusionTrace with
  | some ft => validateFusionWithReason ft
  | none => .ok ()

def validateCrossChecks (b : CrossBundle) (irPrimary : IrModule) : Except String Unit :=
  let u := b.usageClaim
  let tc := b.tbdrCtx
  let extMask := irLiveExternalSamplerMask irPrimary
  let allMask := irAllLiveSamplerMask irPrimary
  if irPrimary.isVs != u.isVs then
    .error "cross: primary IR stage mismatches usageClaim.isVs"
  else if (match b.d3dbcTrace, b.optTrace with
           | some dt, some ot => !eqB dt.ir ot.preIr
           | _, _ => false) then
    .error "cross: d3dbcTrace.ir mismatches optTrace.preIr"
  else if (match b.optTrace, b.abiTrace with
           | some ot, some abt => !eqB ot.postIr abt.preIr
           | _, _ => false) then
    .error "cross: optTrace.postIr mismatches abiTrace.preIr"
  else if (match b.d3dbcTrace, b.optTrace, b.abiTrace with
           | some dt, none, some abt => !eqB dt.ir abt.preIr
           | _, _, _ => false) then
    .error "cross: d3dbcTrace.ir mismatches abiTrace.preIr (no optTrace)"
  else if (match b.abiTrace, b.airTrace with
           | some abt, some at' => !eqB abt.postIr at'.preIr
           | _, _ => false) then
    .error "cross: abiTrace.postIr mismatches airTrace.preIr"
  else if (match b.abiTrace, b.mslTrace with
           | some abt, some mt => !eqB abt.postIr mt.ir
           | _, _ => false) then
    .error "cross: abiTrace.postIr mismatches mslTrace.ir"
  else if (match b.airTrace, b.mslTrace with
           | some at', some mt => !eqB at'.preIr mt.ir
           | _, _ => false) then
    .error "cross: airTrace.preIr mismatches mslTrace.ir"
  else if (match b.serialIr with
           | some sIr => !irFusedReplacementValid sIr irPrimary u.fusedTilePairs
           | none => false) then
    .error "cross: serialIr -> primaryIr fused tile replacement invalid"
  else if (match b.serialIr, b.mslTrace with
           | some sIr, some mt => !irFusedReplacementValid sIr mt.ir u.fusedTilePairs
           | _, _ => false) then
    .error "cross: serialIr -> mslTrace.ir fused tile replacement invalid"
  else if irMayDiscard irPrimary &&
          (!u.psUsesDiscard || tc.fullOverColorMask != 0 || tc.fullOverDepth || u.fragmentlessDepthOnly) then
    .error "cross: discard-capable IR violates usageClaim/fullOver/fragmentless guard"
  else if irWritesDepth irPrimary && (!u.psWritesDepth || u.fragmentlessDepthOnly) then
    .error "cross: depth-writing IR violates usageClaim/fragmentless guard"
  else if (extMask &&& u.samplerMask) != extMask then
    .error "cross: usageClaim.samplerMask omits live external IR sampler"
  else if (allMask &&& u.samplerMask) != allMask then
    .error "cross: usageClaim.samplerMask omits live IR sampler"
  else if u.fragmentlessDepthOnly &&
          (u.isVs || tc.colorWriteMask != 0 || !tc.hasDepthOrStencil ||
           irMayDiscard irPrimary || irWritesDepth irPrimary || !(irFusedTilePairs irPrimary).isEmpty) then
    .error "cross: fragmentlessDepthOnly violates TBDR or shader invariants"
  else if !pairListEqSet (irFusedTilePairs irPrimary) u.fusedTilePairs then
    .error "cross: primary IR fusedTilePairs mismatch usageClaim"
  else if !checkTbdrTileBindings tc u.fusedTilePairs then
    .error "cross: TBDR draw context tile bindings invalid"
  else if (match b.airTrace with
           | some at' =>
             !pairListEqSet (irFusedTilePairs at'.preIr) u.fusedTilePairs ||
             !checkAirTileBindings at'.air u.fusedTilePairs ||
             (irMayDiscard at'.preIr && !u.psUsesDiscard) ||
             (irWritesDepth at'.preIr && !u.psWritesDepth)
           | none => false) then
    .error "cross: AIR trace cross-binding mismatch"
  else if (match b.mslTrace with
           | some mt =>
             !pairListEqSet (irFusedTilePairs mt.ir) u.fusedTilePairs ||
             !checkMslTileBindings mt.prog.abi u.fusedTilePairs ||
             (mt.prog.abi.writesDepth && !u.psWritesDepth) ||
             (irMayDiscard mt.ir && !u.psUsesDiscard)
           | none => false) then
    .error "cross: MSL trace cross-binding mismatch"
  else if (match b.abiTrace with
           | some abt =>
             !pairListEqSet abt.cfg.fusedTilePairs u.fusedTilePairs ||
             ((abt.abi.halfSampleSafeMask &&& fusedTileMaskOf u.fusedTilePairs) != 0)
           | none => false) then
    .error "cross: ABI trace cross-binding mismatch"
  else if (match b.d3dbcTrace with
           | some dt =>
             if dt.cppDecoded.isVs != u.isVs then true
             else if !u.isVs then
               (d3dbcPsUsesDiscard dt.cppDecoded && !u.psUsesDiscard) ||
               (d3dbcPsWritesDepth dt.cppDecoded && !u.psWritesDepth) ||
               ((u.psWrittenColorMask &&& d3dbcPsUncondFullColorMask dt.cppDecoded) != u.psWrittenColorMask)
             else
               let (vsXf, vsTc) := d3dbcVsPosTransformFacts dt.cppDecoded
               (u.vsIsDirectNdcPassThrough && vsXf.kind != 1) ||
               (u.vsPosTransformKind != 0 &&
                 (u.vsPosTransformKind != vsXf.kind || u.vsPosConstRegs != vsXf.constRegs)) ||
               !(List.range 8).all fun t =>
                 let claimed := u.vsPassthroughTexcoord.getD t (-1)
                 if claimed >= 0 then claimed == vsTc.getD t (-1) else true
           | none => false) then
    .error "cross: D3DBC usage facts mismatch usageClaim"
  else if (match b.loweringTrace, b.drawOpId with
           | some _, none => true
           | some lt, some oid =>
             let m4Bad := match findMetal4DrawAndState lt oid with
               | none => true
               | some ad =>
                 match ad.shaderTileInputs with
                 | none => true
                 | some sti =>
                   !pairListEqSet sti u.fusedTilePairs ||
                   ad.physColorCount != tc.physColorCount ||
                   !(List.range 8).all (fun l => getNatAt ad.logToPhys l 255 == getNatAt tc.logToPhys l 255) ||
                   !ad.tileReadPhys.all (tc.tileReadPhys.contains ·) ||
                   !tc.tileReadPhys.all (ad.tileReadPhys.contains ·)
             let d9Bad := match findD3d9DrawById lt oid with
               | none => true
               | some none => false
               | some (some fw) =>
                 if !u.isVs then
                   fw.psUsesDiscard != u.psUsesDiscard ||
                   (fw.psWrittenMask &&& u.psWrittenColorMask) != fw.psWrittenMask
                 else
                   fw.vsPassThroughOrPosT &&
                     !(u.vsIsDirectNdcPassThrough || u.vsPosTransformKind != 0)
             m4Bad || d9Bad
           | none, _ => false) then
    .error "cross: lowering trace cross-binding mismatch"
  else if (let badPsCoordInsts : Bool :=
             match b.d3dbcTrace, b.psCoordTrace with
             | some dt, some pct =>
               pct.major != dt.cppDecoded.major ||
               pct.insts.map (·.opcode) != dt.cppDecoded.insts.toList.map (·.opcode)
             | _, _ => false
           badPsCoordInsts) then
    .error "cross: psCoordTrace instructions mismatch d3dbcTrace"
  else if (let badPsCoord : Bool :=
             match b.psCoordTrace with
             | some pct =>
               !(u.fusedTilePairs.all fun (s, _) =>
                 match pct.claimed[s]? with
                 | some pr => psCoordProof1To1Ok pr
                 | none => false)
             | none => false
           badPsCoord) then
    .error "cross: psCoordTrace lacks valid 1:1 proof for fused tile sampler"
  else if (match b.fusionTrace, b.subpassIdx with
           | some ft, some sp =>
             let spLp := ft.plan.logicalToPhysical.getD sp []
             !ft.plan.eligible ||
             !(List.range 8).all (fun l => getNatAt spLp l 255 == getNatAt tc.logToPhys l 255)
           | _, _ => false) then
    .error "cross: fusionTrace plan ineligible or logToPhys mismatch"
  else
    .ok ()

private def allCrossSections : List String :=
  ["SERIAL_IR", "D3DBC", "OPT_TRACE", "ABI", "AIR_TRACE", "MSL", "LOWERING", "PS_COORD", "FUSION"]

def hasCrossSection (b : CrossBundle) (name : String) : Bool :=
  match name with
  | "SERIAL_IR" => b.serialIr.isSome
  | "D3DBC" => b.d3dbcTrace.isSome
  | "OPT_TRACE" => b.optTrace.isSome
  | "ABI" => b.abiTrace.isSome
  | "AIR_TRACE" => b.airTrace.isSome
  | "MSL" => b.mslTrace.isSome
  | "LOWERING" => b.loweringTrace.isSome
  | "PS_COORD" => b.psCoordTrace.isSome
  | "FUSION" => b.fusionTrace.isSome
  | _ => false

private def listHasDupStr : List String → Bool
  | [] => false
  | x :: xs => xs.contains x || listHasDupStr xs

def checkRequiredSections (b : CrossBundle) : Except String Unit :=
  if b.requiredSections.isEmpty then
    .error "cross: requiredSections must not be empty"
  else if listHasDupStr b.requiredSections then
    .error "cross: duplicate entry in requiredSections"
  else match b.requiredSections.find? (fun name => !allCrossSections.contains name) with
  | some unk => .error s!"cross: unknown required section '{unk}'"
  | none =>
    match b.requiredSections.find? (fun name => !hasCrossSection b name) with
    | some missing => .error s!"cross: missing required section '{missing}'"
    | none =>
      match allCrossSections.find? (fun name =>
          hasCrossSection b name && !b.requiredSections.contains name) with
      | some unlisted => .error s!"cross: present section '{unlisted}' missing from requiredSections"
      | none =>
        if b.drawOpId.isSome && b.loweringTrace.isNone then
          .error "cross: drawOpId present without LOWERING section"
        else if b.subpassIdx.isSome && b.fusionTrace.isNone then
          .error "cross: subpassIdx present without FUSION section"
        else if b.optTrace.isSome && b.d3dbcTrace.isNone then
          .error "cross: OPT_TRACE requires D3DBC section"
        else if b.abiTrace.isSome &&
            (b.d3dbcTrace.isNone || b.optTrace.isNone ||
             (b.airTrace.isNone && b.mslTrace.isNone)) then
          .error "cross: ABI requires D3DBC, OPT_TRACE, and AIR_TRACE or MSL section"
        else if b.fusionTrace.isSome &&
            (b.psCoordTrace.isNone || b.loweringTrace.isNone ||
             (!b.usageClaim.fusedTilePairs.isEmpty && b.serialIr.isNone)) then
          .error "cross: FUSION requires PS_COORD, LOWERING, and SERIAL_IR when fusedTilePairs non-empty"
        else .ok ()

def validateCrossBundleWithReason (b : CrossBundle) : Except String Unit :=
  match checkRequiredSections b with
  | .error e => .error e
  | .ok () =>
    match primaryIrOf b with
    | none => .error "cross: missing primary shader artifact"
    | some irPrimary =>
      match checkSubValidators b with
      | .error e => .error e
      | .ok () => validateCrossChecks b irPrimary

def validateCrossBundle (b : CrossBundle) : Bool :=
  match validateCrossBundleWithReason b with
  | .ok () => true
  | .error _ => false

end Dxmt9CrossValidator