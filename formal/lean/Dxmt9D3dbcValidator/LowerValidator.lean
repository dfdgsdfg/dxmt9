import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.SymAst
import Dxmt9Semantics.D3dbcSemantics
import Dxmt9Semantics.D3dbcTexSampleSemantics
import Dxmt9Semantics.ShaderAluParitySemantics
import Dxmt9Semantics.ShaderControlFlowSemantics
import Dxmt9D3dbcValidator.D3dbcDecode
import Dxmt9D3dbcValidator.D3dbcInline
import Dxmt9D3dbcValidator.D3dbcLang
import Dxmt9D3dbcValidator.LowerSym

/-!
# Certified D3DBC Front-End — `LOWER_TRACE_V1` Validator (`F-SHADER-5.1`–`5.3`)

Certifies `translateD3DBytecodeToShaderIR` + `lowerD3dbcToSsaIr` in three stages:
1. `validateD3dbcDecode`: independently re-decodes `rawWords` and inlines acyclic
   subroutines, asserting exact equality against `cppDecoded`.
2. `validateLowerDecls`: independently checks `defFloats`, `defInts`, `defBools`,
   `hasRuntimeConstWrites`, relative-indexed `scratches`, and input/output/sampler
   declarations.
3. `validateLowerBody`: O(N) anchor-step lockstep symbolic validator over
   structured regions (`BLOCK`/`STEP`, `IF`, `LOOP`/`REP`, `BREAK`, `CALL`,
   `CALL_RET`, `RET`, `DEAD_SKIP`), merge `Phi` parity, loop `dirtyRegs`
   completeness, loop count clamp `[0, 255]`, and epilogue `StoreOutput`
   (including SM 1.x `r0 -> oC0` and output saturation).
-/

namespace Dxmt9D3dbcValidator

open Dxmt9AirValidator
open Dxmt9Semantics.D3dbc
open Dxmt9Semantics.ShaderControlFlow
open Dxmt9Semantics.ShaderAluParity

structure LowerInputMeta where
  inId : Nat
  regIdx : Nat
  semanticOrd : Nat
  usage : Nat
  usageIdx : Nat
  locationIdx : Nat
  centroid : Bool
  deriving DecidableEq, Repr, BEq, Inhabited

structure LowerOutputMeta where
  outId : Nat
  regIdx : Nat
  semanticOrd : Nat
  usage : Nat
  usageIdx : Nat
  locationIdx : Nat
  originKindOrd : Nat
  lanes : Nat
  deriving DecidableEq, Repr, BEq, Inhabited

structure LowerSamplerMeta where
  smpId : Nat
  regIdx : Nat
  texTypeOrd : Nat
  deriving DecidableEq, Repr, BEq, Inhabited

structure LowerDecls where
  defInts : List (Nat × UInt32 × UInt32 × UInt32 × UInt32)
  defBools : List (Nat × Bool)
  scratchKinds : List (Nat × Nat × Nat) -- (sid, originKindOrd, count)
  inputMeta : List LowerInputMeta
  outputMeta : List LowerOutputMeta
  samplerMeta : List LowerSamplerMeta
  deriving DecidableEq, Repr, BEq, Inhabited

structure LowerStep where
  pc : Nat
  instBegin : Nat
  instEnd : Nat
  dstReg : Option D3dRegKey
  writtenVal : Option Nat
  legacyTexm : Option Nat
  padCount : Nat
  deriving DecidableEq, Repr, BEq, Inhabited

inductive LowerTraceNode where
  | block (bid : Nat) (steps : List LowerStep)
  | ifNode (pc : Nat) (condBlock condVal condInstBegin : Nat) (mergeBlock : Option Nat)
      (thenExit elseIncoming : Option Nat) (thenTerm elseTerm : Bool)
      (isPredGuard : Bool) (thenBody elseBody : List LowerTraceNode)
      (mergeMap : List (Nat × Nat × Nat))
  | loopNode (pc preheader header exitBlock iterPhi : Nat) (aLPhi : Option Nat)
      (countVal condInstBegin : Nat) (isLoop : Bool) (latch : Option Nat)
      (dirtyPhis : List (Nat × Nat × Nat)) (exitMap : List (Nat × Nat × Nat))
      (body : List LowerTraceNode)
  | breakNode (pc predBlock exitBlock : Nat) (condVal condBlock : Option Nat)
      (condInstBegin : Nat)
  | callNode (callId entry callBody : Nat) (callExit : Option Nat)
      (exitMap : List (Nat × Nat × Nat)) (body : List LowerTraceNode)
  | callRetNode (pc predBlock exitBlock : Nat)
  | retNode (pc block : Nat) (isEpilogue : Bool) (epilogueInstBegin : Nat)
  | deadSkip (pcBegin pcEnd : Nat)

structure LowerTrace where
  strictFloat : Bool
  rawWords : Array UInt32
  cppDecoded : DecodedD3dbc
  decls : LowerDecls
  ir : IrModule
  body : List LowerTraceNode

-- Opcode constants matching `dxmt9_d3d9_bytecode.hpp`
private def opNOP : Nat := 0
private def opMOV : Nat := 1
private def opADD : Nat := 2
private def opSUB : Nat := 3
private def opMAD : Nat := 4
private def opMUL : Nat := 5
private def opRCP : Nat := 6
private def opRSQ : Nat := 7
private def opDP3 : Nat := 8
private def opDP4 : Nat := 9
private def opMIN : Nat := 10
private def opMAX : Nat := 11
private def opSLT : Nat := 12
private def opSGE : Nat := 13
private def opEXP : Nat := 14
private def opLOG : Nat := 15
private def opLIT : Nat := 16
private def opDST : Nat := 17
private def opLRP : Nat := 18
private def opFRC : Nat := 19
private def opM4x4 : Nat := 20
private def opM4x3 : Nat := 21
private def opM3x4 : Nat := 22
private def opM3x3 : Nat := 23
private def opM3x2 : Nat := 24
private def opCALL : Nat := 25
private def opCALLNZ : Nat := 26
private def opLOOP : Nat := 27
private def opRET : Nat := 28
private def opENDLOOP : Nat := 29
private def opLABEL : Nat := 30
private def opDCL : Nat := 31
private def opPOW : Nat := 32
private def opCRS : Nat := 33
private def opSGN : Nat := 34
private def opABS : Nat := 35
private def opNRM : Nat := 36
private def opSINCOS : Nat := 37
private def opREP : Nat := 38
private def opENDREP : Nat := 39
private def opIF : Nat := 40
private def opIFC : Nat := 41
private def opELSE : Nat := 42
private def opENDIF : Nat := 43
private def opBREAK : Nat := 44
private def opBREAKC : Nat := 45
private def opMOVA : Nat := 46
private def opDEFB : Nat := 47
private def opDEFI : Nat := 48
private def opTEXCOORD : Nat := 64
private def opTEXKILL : Nat := 65
private def opTEX : Nat := 66
private def opTEXBEM : Nat := 67
private def opTEXBEML : Nat := 68
private def opTEXREG2AR : Nat := 69
private def opTEXREG2GB : Nat := 70
private def opTEXM3x2PAD : Nat := 71
private def opTEXM3x2TEX : Nat := 72
private def opTEXM3x3PAD : Nat := 73
private def opTEXM3x3TEX : Nat := 74
private def opTEXM3x3DIFF : Nat := 75
private def opTEXM3x3SPEC : Nat := 76
private def opTEXM3x3VSPEC : Nat := 77
private def opEXPP : Nat := 78
private def opLOGP : Nat := 79
private def opCND : Nat := 80
private def opDEF : Nat := 81
private def opTEXREG2RGB : Nat := 82
private def opTEXDP3TEX : Nat := 83
private def opTEXM3x2DEPTH : Nat := 84
private def opTEXDP3 : Nat := 85
private def opTEXM3x3 : Nat := 86
private def opTEXDEPTH : Nat := 87
private def opCMP : Nat := 88
private def opBEM : Nat := 89
private def opDP2ADD : Nat := 90
private def opDSX : Nat := 91
private def opDSY : Nat := 92
private def opTEXLDD : Nat := 93
private def opSETP : Nat := 94
private def opTEXLDL : Nat := 95
private def opBREAKP : Nat := 96

private def bitsTwoF32 : F32Bits := 0x40000000
private def bits128F32 : F32Bits := 0x43000000
private def bitsNeg128F32 : F32Bits := 0xc3000000
private def bitsMinNormalF32 : F32Bits := 0x00800000
private def bitsScale24F32 : F32Bits := 0x4b800000
private def bits24F32 : F32Bits := 0x41c00000
private def bitsNegFltMaxF32 : F32Bits := 0xff7fffff

/-- Exact IEEE-754 round-to-nearest-even conversion from two's-complement `i32`
    bits to `float32` bits (pure `Init`, zero host float dependency). -/
def i32ToF32Bits (w : UInt32) : F32Bits :=
  if w == 0 then 0
  else
    let sign : Nat := if (w &&& 0x80000000) != 0 then 1 else 0
    let mag : Nat := if sign == 1 then (4294967296 - w.toNat) else w.toNat
    let rec findMsb : Nat → Nat → Nat
      | 0, _ => 0
      | fuel + 1, k => if (mag >>> k) != 0 then k else findMsb fuel (k - 1)
    let msb := findMsb 32 31
    let exp := msb + 127
    let mant : Nat :=
      if msb ≤ 23 then
        (mag <<< (23 - msb)) &&& 0x7fffff
      else
        let shift := msb - 23
        let truncated := mag >>> shift
        let remMask := (1 <<< shift) - 1
        let rem := mag &&& remMask
        let half := 1 <<< (shift - 1)
        let roundUp := rem > half || (rem == half && (truncated &&& 1) == 1)
        let rounded := if roundUp then truncated + 1 else truncated
        rounded
    let (exp', mant') :=
      if msb > 23 && mant >= 0x1000000 then (exp + 1, 0)
      else (exp, mant &&& 0x7fffff)
    UInt32.ofNat ((sign <<< 31) ||| (exp' <<< 23) ||| mant')

-- ============================================================================
-- Stage 1: Raw `u32[]` Decode & Subroutine Inlining Parity (`F-SHADER-5.2`)
-- ============================================================================

def validateD3dbcDecode (rawWords : Array UInt32) (cppDecoded : DecodedD3dbc) :
    Except String DecodedD3dbc := do
  let dec ← decodeD3dbcWords rawWords
  let inlined ← inlineD3dbcSubroutines dec
  if inlined ≠ cppDecoded then
    .error "cpp decoded ShaderIR does not match Lean decode + inline"
  else
    .ok inlined

-- ============================================================================
-- Stage 2: Independent Declaration Checking (`F-SHADER-5.3`)
-- ============================================================================

private def lookupDefFloat4 (defs : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits))
    (idx : Nat) : Option (F32Bits × F32Bits × F32Bits × F32Bits) :=
  (defs.find? fun e => e.1 == idx).map fun e => (e.2.1, e.2.2.1, e.2.2.2.1, e.2.2.2.2)

private def lookupDefInt4 (defs : List (Nat × UInt32 × UInt32 × UInt32 × UInt32))
    (idx : Nat) : Option (UInt32 × UInt32 × UInt32 × UInt32) :=
  (defs.find? fun e => e.1 == idx).map fun e => (e.2.1, e.2.2.1, e.2.2.2.1, e.2.2.2.2)

private def lookupDefBool (defs : List (Nat × Bool)) (idx : Nat) : Option Bool :=
  (defs.find? fun e => e.1 == idx).map (·.2)

private def insertAssoc {α : Type} (xs : List (Nat × α)) (k : Nat) (v : α) : List (Nat × α) :=
  match xs with
  | [] => [(k, v)]
  | (k0, v0) :: rest =>
    if k0 == k then (k, v) :: rest
    else (k0, v0) :: insertAssoc rest k v

private structure ExpectedDecls where
  defFloats : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits)
  defInts : List (Nat × UInt32 × UInt32 × UInt32 × UInt32)
  defBools : List (Nat × Bool)
  hasRuntimeConstWrites : Bool
  needTempScratch : Bool
  needTexOutScratch : Bool
  maxTempScratch : Nat
  maxTexOutScratch : Nat

private def scanExpectedDecls (prog : DecodedD3dbc) : ExpectedDecls :=
  let init : ExpectedDecls := {
    defFloats := [], defInts := [], defBools := [],
    hasRuntimeConstWrites := false,
    needTempScratch := false, needTexOutScratch := false,
    maxTempScratch := 1, maxTexOutScratch := 1
  }
  prog.insts.foldl (fun acc inst =>
    let op := inst.opcode
    if op == opDEF && inst.operands.size >= 5 &&
       !d3dbcHasRelAddrBit (inst.operands.getD 0 0).toNat then
      let dstTok := (inst.operands.getD 0 0).toNat
      let rk := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType dstTok) prog.isVs
      if rk == 2 then
        let idx := d3dbcDecodeRegisterIndex dstTok
        let v := (inst.operands.getD 1 0, inst.operands.getD 2 0,
                  inst.operands.getD 3 0, inst.operands.getD 4 0)
        { acc with defFloats := insertAssoc acc.defFloats idx v }
      else acc
    else if op == opDEFI && inst.operands.size >= 5 then
      let dstTok := (inst.operands.getD 0 0).toNat
      let rk := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType dstTok) prog.isVs
      if rk == 7 then
        let idx := d3dbcDecodeRegisterIndex dstTok
        let v := (inst.operands.getD 1 0, inst.operands.getD 2 0,
                  inst.operands.getD 3 0, inst.operands.getD 4 0)
        { acc with defInts := insertAssoc acc.defInts idx v }
      else acc
    else if op == opDEFB && inst.operands.size >= 2 then
      let dstTok := (inst.operands.getD 0 0).toNat
      let rk := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType dstTok) prog.isVs
      if rk == 11 then
        let idx := d3dbcDecodeRegisterIndex dstTok
        { acc with defBools := insertAssoc acc.defBools idx (inst.operands.getD 1 0 != (0 : UInt32)) }
      else acc
    else if op == opDCL && inst.operands.size >= 2 then
      let op1 := (inst.operands.getD 1 0).toNat
      let rk := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType op1) prog.isVs
      let ri := d3dbcDecodeRegisterIndex op1
      let ri' := if !prog.isVs && prog.major == 1 && rk == 6 then min ri 7 else ri
      if prog.isVs && rk == 6 then
        { acc with maxTexOutScratch := max acc.maxTexOutScratch (ri' + 1) }
      else acc
    else
      let rtcw := acc.hasRuntimeConstWrites ||
        (d3dbcOpcodeWritesFirstOperand op && inst.operands.size > 0 &&
          d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType (inst.operands.getD 0 0).toNat)
            prog.isVs == 2)
      let acc1 := { acc with hasRuntimeConstWrites := rtcw }
      (List.range inst.operands.size).foldl (fun a i =>
        if (op == 30 || op == 25 || op == 26) && i == 0 then a
        else if (op == opDEF || op == opDEFI || op == opDEFB) && i > 0 then a
        else
          let tok := (inst.operands.getD i 0).toNat
          let rk := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType tok) prog.isVs
          let ri := d3dbcDecodeRegisterIndex tok
          let isRel := inst.relAddrTokens.getD i 0 != 0
          let a' :=
            if rk == 0 then { a with maxTempScratch := max a.maxTempScratch (ri + 1) }
            else if rk == 6 then { a with maxTexOutScratch := max a.maxTexOutScratch (ri + 1) }
            else a
          if isRel && rk == 0 then { a' with needTempScratch := true }
          else if isRel && prog.isVs && rk == 6 then { a' with needTexOutScratch := true }
          else a') acc1) init

private def sameDefFloats (a b : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits)) : Bool :=
  a.length == b.length && a.all fun e => lookupDefFloat4 b e.1 == some (e.2.1, e.2.2.1, e.2.2.2.1, e.2.2.2.2)

private def sameDefInts (a b : List (Nat × UInt32 × UInt32 × UInt32 × UInt32)) : Bool :=
  a.length == b.length && a.all fun e => lookupDefInt4 b e.1 == some (e.2.1, e.2.2.1, e.2.2.2.1, e.2.2.2.2)

private def sameDefBools (a b : List (Nat × Bool)) : Bool :=
  a.length == b.length && a.all fun e => lookupDefBool b e.1 == some e.2

private def findScratchByKind (decls : LowerDecls) (rk : Nat) : Option Nat :=
  (decls.scratchKinds.find? fun e => e.2.1 == rk).map (·.1)

private def findInputId (decls : LowerDecls) (regIdx : Nat) : Option Nat :=
  (decls.inputMeta.find? fun m => m.regIdx == regIdx).map (·.inId)

private def findInputIdByRegAndKind (prog : DecodedD3dbc) (decls : LowerDecls)
    (rk regIdx : Nat) : Option Nat :=
  if rk == 13 then
    let wantSem := if regIdx == 0 then 6 else 7
    (decls.inputMeta.find? fun m => m.regIdx == regIdx && m.semanticOrd == wantSem).map (·.inId)
  else if !prog.isVs && prog.major < 3 && rk == 6 then
    (decls.inputMeta.find? fun m => m.regIdx == regIdx && m.semanticOrd == 3).map (·.inId)
  else if !prog.isVs && prog.major < 3 && rk == 1 then
    (decls.inputMeta.find? fun m => m.regIdx == regIdx && m.semanticOrd == 2).map (·.inId)
  else if !prog.isVs && rk == 6 then
    (decls.inputMeta.find? fun m => m.regIdx == regIdx && m.semanticOrd != 6 && m.semanticOrd != 7).map (·.inId)
  else
    findInputId decls regIdx

private def findSamplerId (decls : LowerDecls) (sampIdx : Nat) : Option Nat :=
  (decls.samplerMeta.find? fun m => m.regIdx == sampIdx).map (·.smpId)

def validateLowerDecls (prog : DecodedD3dbc) (decls : LowerDecls) (ir : IrModule) :
    Except String Unit := do
  if ir.blocks.isEmpty then throw "empty ir module"
  if ir.isVs != prog.isVs || ir.major != prog.major || ir.minor != prog.minor then
    throw "stage/version mismatch between decoded D3DBC and IrModule"
  let exp := scanExpectedDecls prog
  if ir.hasRuntimeConstWrites != exp.hasRuntimeConstWrites then
    throw "hasRuntimeConstWrites mismatch"
  if !sameDefFloats exp.defFloats ir.defFloats then
    throw "defFloats mismatch"
  if !sameDefInts exp.defInts decls.defInts then
    throw "defInts mismatch"
  if !sameDefBools exp.defBools decls.defBools then
    throw "defBools mismatch"
  let expScratchCount := (if exp.needTempScratch then 1 else 0) +
                         (if exp.needTexOutScratch then 1 else 0)
  if ir.scratchCounts.size != expScratchCount || decls.scratchKinds.length != expScratchCount then
    throw "scratch count mismatch"
  if exp.needTempScratch then
    match decls.scratchKinds.find? fun e => e.2.1 == 0 with
    | none => throw "missing Temp scratch declaration"
    | some (sid, _, cnt) =>
      if cnt != max exp.maxTempScratch 32 || ir.scratchCounts.getD sid 0 != cnt then
        throw "Temp scratch size mismatch"
  if exp.needTexOutScratch then
    match decls.scratchKinds.find? fun e => e.2.1 == 6 with
    | none => throw "missing TexCoordOut scratch declaration"
    | some (sid, _, cnt) =>
      if cnt != max exp.maxTexOutScratch 12 || ir.scratchCounts.getD sid 0 != cnt then
        throw "TexCoordOut scratch size mismatch"
  if decls.inputMeta.length != ir.inputs.size then
    throw "input metadata count mismatch"
  if decls.outputMeta.length != ir.outputs.size then
    throw "output metadata count mismatch"
  if decls.samplerMeta.length != ir.samplers.size then
    throw "sampler metadata count mismatch"
  for sm in decls.samplerMeta do
    let expTt := prog.samplerTexTypes.getD sm.regIdx 0
    if sm.texTypeOrd != expTt then
      throw s!"sampler {sm.regIdx} texture type mismatch"

-- ============================================================================
-- Stage 3: O(N) Anchor-Step Lockstep Symbolic Validator (`F-SHADER-5.3`)
-- ============================================================================

private def irLanes (ir : IrModule) (id : Nat) : Nat :=
  (ir.insts[id]?.map (·.ty.lanes)).getD 4

private def isConstInstPayload : IrPayload → Bool
  | .constFloat _ | .constFloat4 .. | .constInt _ | .constUInt _ | .constBool _ => true
  | _ => false

private def isConstTree (ir : IrModule) : Nat → Nat → Bool
  | 0, _ => false
  | fuel + 1, id =>
    match ir.insts[id]? with
    | none => false
    | some inst =>
      if isConstInstPayload inst.payload then true
      else match inst.payload with
        | .constructVec e0 e1 e2 e3 cnt =>
          (List.range (min 4 cnt)).all fun k =>
            isConstTree ir fuel ([e0, e1, e2, e3].getD k 0)
        | .swizzle src .. => isConstTree ir fuel src
        | .extractLane src _ => isConstTree ir fuel src
        | _ => false

private def symOfIrAt (ir : IrModule) (instBegin : Nat) (isRoot : Bool) :
    Nat → Nat → Nat → SymS
  | 0, id, lane => .leaf (.var id lane)
  | depth + 1, id, lane =>
    match ir.insts[id]? with
    | none => sUndef
    | some inst =>
      let inStep := id >= instBegin
      let forceInline :=
        isRoot || inStep || isConstInstPayload inst.payload ||
        (match inst.payload with
         | .loadInput _ => true
         | .constructVec .. => isConstTree ir 4 id
         | _ => false)
      if !forceInline then
        .leaf (.var id lane)
      else
        let getL := fun (x l : Nat) =>
          let xl := if irLanes ir x == 1 then 0 else l
          symOfIrAt ir instBegin false depth x xl
        match inst.payload with
        | .constFloat b => .leaf (.f32 b)
        | .constFloat4 x0 x1 x2 x3 => .leaf (.f32 ([x0, x1, x2, x3].getD lane 0))
        | .constInt w => .leaf (.i32 w)
        | .constUInt w => .leaf (.i32 w)
        | .constBool b => .leaf (.bool b)
        | .loadInput iid => .leaf (.input iid lane)
        | .loadConstFloat idx none => .constFloat (.leaf (.i32 (UInt32.ofNat idx))) lane
        | .loadConstFloat idx (some rel) =>
          .constFloat (.bin (.ibin .add) (.leaf (.i32 (UInt32.ofNat idx))) (getL rel 0)) lane
        | .loadConstInt idx => .leaf (.constInt idx lane)
        | .loadConstBool idx => .leaf (.runtimeUniform .drawVolatile idx 0)
        | .loadScratch sid idx => .scratchLoad sid 0 (getL idx 0) lane
        | .loadRuntimeUniform src field idx =>
          .leaf (.runtimeUniform src (field.f4Index idx) lane)
        | .loadFunctionConstant fcId => .leaf (.funcConst fcId)
        | .extractLane src l =>
          let sl := if irLanes ir src == 1 then 0 else l
          getL src sl
        | .swizzle src l0 l1 l2 l3 _ =>
          let sl := if irLanes ir src == 1 then 0 else [l0, l1, l2, l3].getD lane 0
          getL src sl
        | .constructVec e0 e1 e2 e3 cnt =>
          if lane < cnt then getL ([e0, e1, e2, e3].getD lane 0) 0 else sUndef
        | .writeMaskMerge base val m =>
          let src := if (m &&& (1 <<< lane)) != 0 then val else base
          getL src lane
        | .unaryOp op src =>
          let sop : Option SymUnaryOp := match op with
            | .neg => some .fneg | .abs => some .fabs | .rcp => some .rcpStrict
            | .rsq => some .frsq | .sqrt => some .fsqrt | .exp2 => some .fexp2
            | .log2 => some .flog2 | .frc => some .ffrc | .sin => some .fsin
            | .cos => some .fcos | .exp => some .fexp | .floor => some .ffloor
            | .round => some .fround | .saturate => some .fsat | .sgn => some .sgn
            | .ddx => some .fddx | .ddy => some .fddy | .castF32ToF16 => some .fpTrunc
            | .castF16ToF32 => some .fpExt | .floatToInt => some .fpToSi
            | .intToFloat => some .siToFp | .not => some .bNot
          match sop with
          | none => .leaf (.var id lane)
          | some u => .un u (getL src lane)
        | .binaryOp op lhs rhs =>
          let lhsSc := (ir.insts[lhs]?.map (·.ty.scalar)).getD .float32
          let isInt := lhsSc == .int32 || lhsSc == .uint32
          match op with
          | .dp2 => .dot2 (getL lhs 0) (getL lhs 1) (getL rhs 0) (getL rhs 1)
          | .dp3 => .dot3 (getL lhs 0) (getL lhs 1) (getL lhs 2)
                          (getL rhs 0) (getL rhs 1) (getL rhs 2)
          | .dp4 => .dot4 (getL lhs 0) (getL lhs 1) (getL lhs 2) (getL lhs 3)
                          (getL rhs 0) (getL rhs 1) (getL rhs 2) (getL rhs 3)
          | .crs =>
            match lane with
            | 0 => .bin (.fbin .sub false)
                     (.bin (.fbin .mul false) (getL lhs 1) (getL rhs 2))
                     (.bin (.fbin .mul false) (getL lhs 2) (getL rhs 1))
            | 1 => .bin (.fbin .sub false)
                     (.bin (.fbin .mul false) (getL lhs 2) (getL rhs 0))
                     (.bin (.fbin .mul false) (getL lhs 0) (getL rhs 2))
            | 2 => .bin (.fbin .sub false)
                     (.bin (.fbin .mul false) (getL lhs 0) (getL rhs 1))
                     (.bin (.fbin .mul false) (getL lhs 1) (getL rhs 0))
            | _ => .leaf (.f32 bitsZeroF32)
          | _ =>
            let bop : Option SymBinaryOp :=
              if isInt then
                match op with
                | .add => some (.ibin .add) | .sub => some (.ibin .sub)
                | .mul => some (.ibin .mul) | .eq => some (.icmp .eq)
                | .ne => some (.icmp .ne) | .lt => some (.icmp .slt)
                | .le => some (.icmp .sle) | .gt => some (.icmp .sgt)
                | .ge => some (.icmp .sge) | .bitAnd => some (.ibin .and)
                | .shr => some (.ibin .lshr) | _ => none
              else
                match op with
                | .add => some (.fbin .add false) | .sub => some (.fbin .sub false)
                | .mul => some (.fbin .mul false) | .div => some (.fbin .div false)
                | .min => some .fmin | .max => some .fmax | .pow => some .pow
                | .slt => some .slt | .sge => some .sge
                | .eq => some (.fcmp .oeq) | .ne => some (.fcmp .une)
                | .gt => some (.fcmp .ogt) | .ge => some (.fcmp .oge)
                | .lt => some (.fcmp .olt) | .le => some (.fcmp .ole)
                | .and => some .bAnd | .or => some .bOr | _ => none
            match bop with
            | none => .leaf (.var id lane)
            | some bo => .bin bo (getL lhs lane) (getL rhs lane)
        | .ternaryOp op a b c =>
          match op with
          | .mad => .tri .fma (getL a lane) (getL b lane) (getL c lane)
          | .lrp => .tri .lrp (getL a lane) (getL b lane) (getL c lane)
          | .cmp => .tri .cmp (getL a lane) (getL b lane) (getL c lane)
          | .cnd => .tri .cnd (getL a lane) (getL b lane) (getL c lane)
          | .select => .tri .select (getL a lane) (getL b lane) (getL c lane)
          | .dp2Add =>
            .bin (.fbin .add false)
                 (.dot2 (getL a 0) (getL a 1) (getL b 0) (getL b 1))
                 (getL c 0)
        | .sampleTex sid kind coord bias ddx ddy _ _ _ bumpDelta =>
          let bv := bias.map (fun b => getL b 0)
          let dxv := ddx.map (fun d => [getL d 0, getL d 1, getL d 2, getL d 3])
          let dyv := ddy.map (fun d => [getL d 0, getL d 1, getL d 2, getL d 3])
          let effCoord := match bumpDelta with
            | some bd =>
              [.bin (.fbin .add false) (getL coord 0) (getL bd 0),
               .bin (.fbin .add false) (getL coord 1) (getL bd 1),
               .leaf (.f32 bitsZeroF32),
               .leaf (.f32 bitsOneF32)]
            | none =>
              [getL coord 0, getL coord 1, getL coord 2, getL coord 3]
          mkSampleSym sid kind .twoD false false false
            effCoord bv dxv dyv lane
        | _ => .leaf (.var id lane)

private def anchorSymLane (ir : IrModule) (id lane : Nat) : SymS :=
  match ir.insts[id]? with
  | none => sUndef
  | some inst =>
    if isConstInstPayload inst.payload ||
       (match inst.payload with | .loadInput _ => true | _ => false) ||
       (match inst.payload with | .constructVec .. => isConstTree ir 4 id | _ => false) then
      symOfIrAt ir (id + 1) true 4 id lane
    else
      .leaf (.var id lane)

private def cmpOpOfControls (ctrl : Nat) : SymBinaryOp :=
  match d3dbcCompareControlToBinOpOrd ctrl with
  | 11 => .fcmp .ogt
  | 9  => .fcmp .oeq
  | 12 => .fcmp .oge
  | 13 => .fcmp .olt
  | 10 => .fcmp .une
  | 14 => .fcmp .ole
  | _  => .fcmp .oeq

private def resolveReg (prog : DecodedD3dbc) (tok : UInt32) : D3dRegKey :=
  let rk := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType tok.toNat) prog.isVs
  let ri := d3dbcDecodeRegisterIndex tok.toNat
  let ri' := if !prog.isVs && prog.major == 1 && rk == 6 then min ri 7 else ri
  (rk, ri')

private structure LowerEnv where
  regs : List (D3dRegKey × Nat)
  legacyTexm : Option Nat
  padCount : Nat
  deriving Repr

private def envGet (env : LowerEnv) (rk : D3dRegKey) : Option Nat :=
  (env.regs.find? fun e => e.1 == rk).map (·.2)

private def updRegList (rk : D3dRegKey) (vid : Nat) : List (D3dRegKey × Nat) → List (D3dRegKey × Nat)
  | [] => [(rk, vid)]
  | (k, v) :: rest => if k == rk then (rk, vid) :: rest else (k, v) :: updRegList rk vid rest

private def envSet (env : LowerEnv) (rk : D3dRegKey) (vid : Nat) : LowerEnv :=
  { env with regs := updRegList rk vid env.regs }

private def envErase (env : LowerEnv) (rk : D3dRegKey) : LowerEnv :=
  { env with regs := env.regs.filter fun e => e.1 != rk }

private def readRegSym (prog : DecodedD3dbc) (decls : LowerDecls) (ir : IrModule)
    (env : LowerEnv) (rk : D3dRegKey) (relOpt : Option SymS) (lane : Nat) : SymS :=
  let (kind, idx) := rk
  match relOpt with
  | some relExpr =>
    if kind == 2 then
      .constFloat (.bin (.ibin .add) (.leaf (.i32 (UInt32.ofNat idx))) relExpr) lane
    else match findScratchByKind decls kind with
      | some sid =>
        .scratchLoad sid 0 (.bin (.ibin .add) (.leaf (.i32 (UInt32.ofNat idx))) relExpr) lane
      | none =>
        if kind == 1 || (!prog.isVs && kind == 6) then
          let eff := .bin (.ibin .add) (.leaf (.i32 (UInt32.ofNat idx))) relExpr
          let matching := decls.inputMeta.filter fun m =>
            m.semanticOrd != 6 && m.semanticOrd != 7
          let sorted := matching.foldl (fun acc m =>
            let rec ins : List LowerInputMeta → List LowerInputMeta
              | [] => [m]
              | x :: xs => if m.regIdx < x.regIdx then m :: x :: xs else x :: ins xs
            ins acc) []
          sorted.foldl (fun acc m =>
            let eq := .bin (.icmp .eq) eff (.leaf (.i32 (UInt32.ofNat m.regIdx)))
            .tri .select eq (.leaf (.input m.inId lane)) acc) (.leaf (.f32 bitsZeroF32))
        else sUndef
  | none =>
    if kind == 2 then
      if !ir.hasRuntimeConstWrites then
        match lookupDefFloat4 ir.defFloats idx with
        | some (x, y, z, w) => .leaf (.f32 ([x, y, z, w].getD lane 0))
        | none => .constFloat (.leaf (.i32 (UInt32.ofNat idx))) lane
      else .constFloat (.leaf (.i32 (UInt32.ofNat idx))) lane
    else if kind == 7 then
      match lookupDefInt4 decls.defInts idx with
      | some (x, y, z, w) =>
        .leaf (.f32 (i32ToF32Bits ([x, y, z, w].getD lane 0)))
      | none => .un .siToFp (.leaf (.constInt idx lane))
    else if kind == 11 then
      match lookupDefBool decls.defBools idx with
      | some b => .leaf (.f32 (if b then bitsOneF32 else bitsZeroF32))
      | none => .tri .select (.leaf (.runtimeUniform .drawVolatile idx 0))
                  (.leaf (.f32 bitsOneF32)) (.leaf (.f32 bitsZeroF32))
    else if kind == 14 then
      match envGet env rk with
      | some vid => .tri .select (anchorSymLane ir vid lane)
                      (.leaf (.f32 bitsOneF32)) (.leaf (.f32 bitsZeroF32))
      | none => .tri .select (.leaf (.bool false))
                  (.leaf (.f32 bitsOneF32)) (.leaf (.f32 bitsZeroF32))
    else if kind == 12 then
      let li := match envGet env rk with
        | some vid => anchorSymLane ir vid 0
        | none => .leaf (.i32 0)
      .un .siToFp li
    else if !prog.isVs && kind == 6 then
      match envGet env rk with
      | some vid => anchorSymLane ir vid lane
      | none =>
        match findInputIdByRegAndKind prog decls kind idx with
        | some iid => .leaf (.input iid lane)
        | none => sUndef
    else if kind == 1 || kind == 13 then
      match findInputIdByRegAndKind prog decls kind idx with
      | some iid => .leaf (.input iid lane)
      | none => sUndef
    else
      match findScratchByKind decls kind with
      | some sid => .scratchLoad sid 0 (.leaf (.i32 (UInt32.ofNat idx))) lane
      | none =>
        match envGet env rk with
        | some vid => anchorSymLane ir vid lane
        | none => .leaf (.f32 bitsZeroF32)

private def evalRelAddrSym (prog : DecodedD3dbc) (decls : LowerDecls) (ir : IrModule)
    (env : LowerEnv) (inst : D3dbcInst) (opIdx : Nat) : Option SymS :=
  let relTok := inst.relAddrTokens.getD opIdx 0
  if relTok == 0 then none
  else
    let relReg := resolveReg prog relTok
    if relReg.1 == 12 then
      some (match envGet env relReg with | some v => anchorSymLane ir v 0 | none => .leaf (.i32 0))
    else
      let swz0 := d3dbcDecodeSwizzleLane relTok.toNat 0
      some (.un .fpToSi (readRegSym prog decls ir env relReg none swz0))

private def applySrcModSym (modCode : Nat) (x : SymS) : SymS :=
  match modCode with
  | 0  => x
  | 1  => .un .fneg x
  | 2  => .bin (.fbin .sub false) x (.leaf (.f32 bitsHalfF32))
  | 3  => .un .fneg (.bin (.fbin .sub false) x (.leaf (.f32 bitsHalfF32)))
  | 4  => .bin (.fbin .sub false) (.bin (.fbin .mul false) x (.leaf (.f32 bitsTwoF32))) (.leaf (.f32 bitsOneF32))
  | 5  => .un .fneg (.bin (.fbin .sub false) (.bin (.fbin .mul false) x (.leaf (.f32 bitsTwoF32))) (.leaf (.f32 bitsOneF32)))
  | 6  => .bin (.fbin .sub false) (.leaf (.f32 bitsOneF32)) x
  | 7  => .bin (.fbin .mul false) x (.leaf (.f32 bitsTwoF32))
  | 8  => .un .fneg (.bin (.fbin .mul false) x (.leaf (.f32 bitsTwoF32)))
  | 11 => .un .fabs x
  | 12 => .un .fneg (.un .fabs x)
  | 13 => .tri .select (.bin (.fcmp .une) x (.leaf (.f32 bitsZeroF32)))
            (.leaf (.f32 bitsZeroF32)) (.leaf (.f32 bitsOneF32))
  | _  => x

private def readSrcLaneWithRegSym (prog : DecodedD3dbc) (decls : LowerDecls) (ir : IrModule)
    (env : LowerEnv) (inst : D3dbcInst) (opIdx lane : Nat) (rk : D3dRegKey)
    (clampSm1 : Bool := true) : SymS :=
  let tok := inst.operands.getD opIdx 0
  let sm := d3dbcDecodeSourceModifier tok.toNat
  let relOpt := evalRelAddrSym prog decls ir env inst opIdx
  let swzL := d3dbcDecodeSwizzleLane tok.toNat lane
  let readL := fun l =>
    let raw := readRegSym prog decls ir env rk relOpt l
    if clampSm1 && !prog.isVs && prog.major == 1 && rk.1 == 2 then
      .bin .fmax (.bin .fmin raw (.leaf (.f32 bitsOneF32))) (.leaf (.f32 bitsNegOneF32))
    else raw
  if sm == 9 then
    .bin (.fbin .mul false) (readL swzL) (.un .rcpStrict (readL (d3dbcDecodeSwizzleLane tok.toNat 2)))
  else if sm == 10 then
    .bin (.fbin .mul false) (readL swzL) (.un .rcpStrict (readL (d3dbcDecodeSwizzleLane tok.toNat 3)))
  else
    applySrcModSym sm (readL swzL)

private def readSrcLaneSym (prog : DecodedD3dbc) (decls : LowerDecls) (ir : IrModule)
    (env : LowerEnv) (inst : D3dbcInst) (opIdx lane : Nat)
    (clampSm1 : Bool := true) : SymS :=
  let tok := inst.operands.getD opIdx 0
  readSrcLaneWithRegSym prog decls ir env inst opIdx lane (resolveReg prog tok) clampSm1

private def strictMulSym (strict : Bool) (a b : SymS) : SymS :=
  if strict then
    .tri .select
      (.bin .bOr (.bin (.fcmp .oeq) a (.leaf (.f32 bitsZeroF32)))
                 (.bin (.fcmp .oeq) b (.leaf (.f32 bitsZeroF32))))
      (.leaf (.f32 bitsZeroF32))
      (.bin (.fbin .mul false) a b)
  else
    .bin (.fbin .mul false) a b

private def strictDot3Sym (strict : Bool) (a0 a1 a2 b0 b1 b2 : SymS) : SymS :=
  if strict then
    let p0 := strictMulSym true a0 b0
    let p1 := strictMulSym true a1 b1
    let p2 := strictMulSym true a2 b2
    .bin (.fbin .add false) (.bin (.fbin .add false) p0 p1) p2
  else .dot3 a0 a1 a2 b0 b1 b2

private def strictDot4Sym (strict : Bool) (a0 a1 a2 a3 b0 b1 b2 b3 : SymS) : SymS :=
  if strict then
    let p0 := strictMulSym true a0 b0
    let p1 := strictMulSym true a1 b1
    let p2 := strictMulSym true a2 b2
    let p3 := strictMulSym true a3 b3
    .bin (.fbin .add false) (.bin (.fbin .add false) p0 p1) (.bin (.fbin .add false) p2 p3)
  else .dot4 a0 a1 a2 a3 b0 b1 b2 b3

private def readPredVecLaneSym (_prog : DecodedD3dbc) (ir : IrModule) (env : LowerEnv)
    (predTok : UInt32) (lane : Nat) : SymS :=
  let predIdx := if predTok != 0 then d3dbcDecodeRegisterIndex predTok.toNat else 0
  let swzL := if predTok != 0 then d3dbcDecodeSwizzleLane predTok.toNat lane else lane
  let base := match envGet env (14, predIdx) with
    | some vid => anchorSymLane ir vid swzL
    | none => .leaf (.bool false)
  if predTok != 0 && d3dbcDecodeSourceModifier predTok.toNat == 13 then
    .un .bNot base
  else base

private def ps1ShiftBits (code : Nat) : Option F32Bits :=
  match code with
  | 1  => some 0x40000000
  | 2  => some 0x40800000
  | 3  => some 0x41000000
  | 13 => some 0x3e000000
  | 14 => some 0x3e800000
  | 15 => some 0x3f000000
  | _  => none

private def expectedOpCoreLane (strict : Bool) (prog : DecodedD3dbc) (decls : LowerDecls)
    (ir : IrModule) (env : LowerEnv) (inst : D3dbcInst) (lane : Nat) : Option SymS :=
  let op := inst.opcode
  let src := fun idx l => readSrcLaneSym prog decls ir env inst idx l
  let srcNoClamp := fun idx l => readSrcLaneSym prog decls ir env inst idx l false
  let legStage := min (d3dbcDecodeRegisterIndex (inst.operands.getD 0 0).toNat) 7
  let legBase := fun l => readRegSym prog decls ir env (6, legStage) none l
  let legDot := .dot3 (legBase 0) (legBase 1) (legBase 2) (src 1 0) (src 1 1) (src 1 2)
  let bumpCoord := fun baseFn bumpFn l =>
    let mat := fun k => .leaf (.runtimeUniform .ffpPsConsts (RuntimeUniformField.f4Index .ffpPsBumpEnvMat legStage) k)
    let bx := bumpFn 0
    let by_ := bumpFn 1
    match l with
    | 0 => .bin (.fbin .add false) (baseFn 0)
             (.bin (.fbin .add false) (.bin (.fbin .mul false) (mat 0) bx)
                                      (.bin (.fbin .mul false) (mat 2) by_))
    | 1 => .bin (.fbin .add false) (baseFn 1)
             (.bin (.fbin .add false) (.bin (.fbin .mul false) (mat 1) bx)
                                      (.bin (.fbin .mul false) (mat 3) by_))
    | 2 => .leaf (.f32 bitsZeroF32)
    | _ => .leaf (.f32 bitsOneF32)
  let norm3 := fun vf l =>
    let dp := strictDot3Sym strict (vf 0) (vf 1) (vf 2) (vf 0) (vf 1) (vf 2)
    strictMulSym strict (vf l) (.un .frsq dp)
  let smp := fun sIdx kind cFn bOpt dxOpt dyOpt =>
    match findSamplerId decls sIdx with
    | none => none
    | some smpId => some (mkSampleSym smpId kind .twoD false false false
        [cFn 0, cFn 1, cFn 2, cFn 3] bOpt dxOpt dyOpt lane)
  let legTexm := fun l =>
    match env.legacyTexm with
    | some vid => anchorSymLane ir vid l
    | none => .leaf (.f32 bitsZeroF32)
  if op == opMOV || op == opMOVA then some (src 1 lane)
  else if op == opADD then some (.bin (.fbin .add false) (src 1 lane) (src 2 lane))
  else if op == opSUB then some (.bin (.fbin .sub false) (src 1 lane) (src 2 lane))
  else if op == opMUL then some (strictMulSym strict (src 1 lane) (src 2 lane))
  else if op == opMAD then
    if strict then some (.bin (.fbin .add false) (strictMulSym true (src 1 lane) (src 2 lane)) (src 3 lane))
    else some (.tri .fma (src 1 lane) (src 2 lane) (src 3 lane))
  else if op == opMIN then some (.bin .fmin (src 1 lane) (src 2 lane))
  else if op == opMAX then some (.bin .fmax (src 1 lane) (src 2 lane))
  else if op == opSLT then some (.bin .slt (src 1 lane) (src 2 lane))
  else if op == opSGE then some (.bin .sge (src 1 lane) (src 2 lane))
  else if op == opRCP then some (.un .rcpStrict (src 1 lane))
  else if op == opRSQ then some (.un .frsq (.un .fabs (src 1 lane)))
  else if op == opEXPP && prog.major < 2 then
    let s := src 1 0
    let fl := .un .ffloor s
    some (match lane with
          | 0 => .un .fexp2 fl
          | 1 => .bin (.fbin .sub false) s fl
          | 2 => .un .fexp2 s
          | _ => .leaf (.f32 bitsOneF32))
  else if op == opEXP || op == opEXPP then some (.un .fexp2 (src 1 lane))
  else if op == opLOGP && prog.major < 2 then
    let absS := .un .fabs (src 1 0)
    let isSub := .bin (.fcmp .olt) absS (.leaf (.f32 bitsMinNormalF32))
    let scaledS := .tri .select isSub (.bin (.fbin .mul false) absS (.leaf (.f32 bitsScale24F32))) absS
    let zScaled := .un .flog2 scaledS
    let zRaw := .tri .select isSub (.bin (.fbin .sub false) zScaled (.leaf (.f32 bits24F32))) zScaled
    let xScaled := .un .ffloor zScaled
    let xRaw := .tri .select isSub (.bin (.fbin .sub false) xScaled (.leaf (.f32 bits24F32))) xScaled
    let mantRaw := .bin (.fbin .mul false) scaledS (.un .fexp2 (.un .fneg xScaled))
    let isZero := .bin (.fcmp .oeq) absS (.leaf (.f32 bitsZeroF32))
    some (match lane with
          | 0 => .tri .select isZero (.leaf (.f32 bitsNegFltMaxF32)) xRaw
          | 1 => .tri .select isZero (.leaf (.f32 bitsOneF32)) mantRaw
          | 2 => .tri .select isZero (.leaf (.f32 bitsNegFltMaxF32)) zRaw
          | _ => .leaf (.f32 bitsOneF32))
  else if op == opLOG || op == opLOGP then some (.un .flog2 (.un .fabs (src 1 lane)))
  else if op == opFRC then some (.un .ffrc (src 1 lane))
  else if op == opABS then some (.un .fabs (src 1 lane))
  else if op == opSGN then some (.un .sgn (src 1 lane))
  else if op == opDSX then some (.un .fddx (src 1 lane))
  else if op == opDSY then some (.un .fddy (src 1 lane))
  else if op == opLRP then
    if strict then
      some (.bin (.fbin .add false)
        (strictMulSym true (src 1 lane) (.bin (.fbin .sub false) (src 2 lane) (src 3 lane)))
        (src 3 lane))
    else
      some (.tri .lrp (src 1 lane) (src 2 lane) (src 3 lane))
  else if op == opCMP then some (.tri .cmp (src 1 lane) (src 2 lane) (src 3 lane))
  else if op == opCND then
    some (.tri .cnd (src 1 lane) (src 2 lane) (src 3 lane))
  else if op == opDP3 then
    if strict then
      let p := fun l => strictMulSym true (src 1 l) (src 2 l)
      some (.bin (.fbin .add false) (.bin (.fbin .add false) (p 0) (p 1)) (p 2))
    else some (.dot3 (src 1 0) (src 1 1) (src 1 2) (src 2 0) (src 2 1) (src 2 2))
  else if op == opDP4 then
    if strict then
      let p := fun l => strictMulSym true (src 1 l) (src 2 l)
      some (.bin (.fbin .add false) (.bin (.fbin .add false) (p 0) (p 1))
                                    (.bin (.fbin .add false) (p 2) (p 3)))
    else some (.dot4 (src 1 0) (src 1 1) (src 1 2) (src 1 3) (src 2 0) (src 2 1) (src 2 2) (src 2 3))
  else if op == opDP2ADD then
    if strict then
      let p := fun l => strictMulSym true (src 1 l) (src 2 l)
      some (.bin (.fbin .add false) (.bin (.fbin .add false) (p 0) (p 1)) (src 3 0))
    else some (.bin (.fbin .add false) (.dot2 (src 1 0) (src 1 1) (src 2 0) (src 2 1)) (src 3 0))
  else if op == opPOW then
    let base := .un .fabs (src 1 lane)
    let exp := src 2 lane
    let raw := .bin .pow base exp
    if strict then
      some (.tri .select (.bin (.fcmp .oeq) exp (.leaf (.f32 bitsZeroF32)))
              (.leaf (.f32 bitsOneF32)) raw)
    else
      some raw
  else if op == opCRS then
    some (match lane with
          | 0 => .bin (.fbin .sub false) (strictMulSym strict (src 1 1) (src 2 2))
                                         (strictMulSym strict (src 1 2) (src 2 1))
          | 1 => .bin (.fbin .sub false) (strictMulSym strict (src 1 2) (src 2 0))
                                         (strictMulSym strict (src 1 0) (src 2 2))
          | 2 => .bin (.fbin .sub false) (strictMulSym strict (src 1 0) (src 2 1))
                                         (strictMulSym strict (src 1 1) (src 2 0))
          | _ => .leaf (.f32 bitsZeroF32))
  else if op == opNRM then
    some (norm3 (fun l => src 1 l) lane)
  else if op == opSINCOS then
    let ang := src 1 0
    some (match lane with | 0 => .un .fcos ang | 1 => .un .fsin ang | _ => .leaf (.f32 bitsZeroF32))
  else if op == opDST then
    some (match lane with
          | 0 => .leaf (.f32 bitsOneF32)
          | 1 => strictMulSym strict (src 1 1) (src 2 1)
          | 2 => src 1 2
          | _ => src 2 3)
  else if op == opLIT then
    let sx := src 1 0; let sy := src 1 1; let sw := src 1 3
    let z0 := .leaf (.f32 bitsZeroF32)
    let cw := .bin .fmax (.bin .fmin sw (.leaf (.f32 bits128F32))) (.leaf (.f32 bitsNeg128F32))
    let p := .bin .pow (.bin .fmax sy z0) cw
    let cond := .bin .bAnd (.bin (.fcmp .ogt) sx z0) (.bin (.fcmp .ogt) sy z0)
    some (match lane with
          | 0 => .leaf (.f32 bitsOneF32)
          | 1 => .bin .fmax sx z0
          | 2 => .tri .select cond p z0
          | _ => .leaf (.f32 bitsOneF32))
  else if op == opM4x4 || op == opM4x3 || op == opM3x4 || op == opM3x3 || op == opM3x2 then
    let rows := d3dbcMatrixConstantRows op
    if lane >= rows then some (.leaf (.f32 bitsZeroF32))
    else
      let baseReg := resolveReg prog (inst.operands.getD 2 0)
      let rowReg := (baseReg.1, baseReg.2 + lane)
      let rowL := fun k => readSrcLaneWithRegSym prog decls ir env inst 2 k rowReg
      if d3dbcMatrixDotLanes op == 4 then
        some (strictDot4Sym strict (src 1 0) (src 1 1) (src 1 2) (src 1 3)
                (rowL 0) (rowL 1) (rowL 2) (rowL 3))
      else
        some (strictDot3Sym strict (src 1 0) (src 1 1) (src 1 2)
                (rowL 0) (rowL 1) (rowL 2))
  else if op == opTEXCOORD then
    if prog.minor >= 4 then some (src 1 lane)
    else some (if lane < 3 then .un .fsat (legBase lane) else .leaf (.f32 bitsOneF32))
  else if op == opTEXBEM || op == opTEXBEML then
    let cFn := bumpCoord legBase (fun l => src 1 l)
    match smp legStage .plain cFn none none none with
    | none => none
    | some sv =>
      if op == opTEXBEML then
        let lum := fun k => .leaf (.runtimeUniform .ffpPsConsts (RuntimeUniformField.f4Index .ffpPsBumpEnvLum legStage) k)
        let rawL := .tri .fma (src 1 2) (lum 0) (lum 1)
        some (.bin (.fbin .mul false) sv (.un .fsat rawL))
      else some sv
  else if op == opBEM then
    some (bumpCoord (fun l => src 1 l) (fun l => src 2 l) lane)
  else if op == opTEXREG2AR then
    let cFn := fun l => match l with | 0 => src 1 3 | 1 => src 1 0 | 2 => .leaf (.f32 bitsZeroF32) | _ => .leaf (.f32 bitsOneF32)
    smp legStage .plain cFn none none none
  else if op == opTEXREG2GB then
    let cFn := fun l => match l with | 0 => src 1 1 | 1 => src 1 2 | 2 => .leaf (.f32 bitsZeroF32) | _ => .leaf (.f32 bitsOneF32)
    smp legStage .plain cFn none none none
  else if op == opTEXREG2RGB then
    smp legStage .plain (fun l => src 1 l) none none none
  else if op == opTEXDP3 then some legDot
  else if op == opTEXDP3TEX then
    let cFn := fun l => match l with | 0 => legDot | 1 | 2 => .leaf (.f32 bitsZeroF32) | _ => .leaf (.f32 bitsOneF32)
    smp legStage .plain cFn none none none
  else if op == opTEXM3x3 then
    some (match lane with | 0 | 1 => legTexm lane | 2 => legDot | _ => .leaf (.f32 bitsOneF32))
  else if op == opTEXM3x2TEX then
    let cFn := fun l => if l == 1 then legDot else legTexm l
    smp legStage .plain cFn none none none
  else if op == opTEXM3x3TEX then
    let cFn := fun l => if l == 2 then legDot else legTexm l
    smp legStage .plain cFn none none none
  else if op == opTEXM3x3SPEC || op == opTEXM3x3VSPEC then
    let nRaw := fun l => if l == 2 then legDot else legTexm l
    let eyeRaw := fun l =>
      if op == opTEXM3x3SPEC then srcNoClamp 2 l
      else
        let s0 := if legStage >= 2 then legStage - 2 else 0
        let s1 := if legStage >= 1 then legStage - 1 else 0
        match l with
        | 0 => readRegSym prog decls ir env (6, s0) none 3
        | 1 => readRegSym prog decls ir env (6, s1) none 3
        | 2 => legBase 3
        | _ => .leaf (.f32 bitsZeroF32)
    let nVec := norm3 nRaw
    let eVec := norm3 eyeRaw
    let ndote := .dot3 (eVec 0) (eVec 1) (eVec 2) (nVec 0) (nVec 1) (nVec 2)
    let twoDot := .bin (.fbin .mul false) (.leaf (.f32 bitsTwoF32)) ndote
    let refl := fun l => .bin (.fbin .sub false) (.bin (.fbin .mul false) twoDot (nVec l)) (eVec l)
    let cFn := fun l => if l < 3 then refl l else .leaf (.f32 bitsOneF32)
    smp legStage .plain cFn none none none
  else if op == opTEX || op == opTEXLDL || op == opTEXLDD then
    let sIdx :=
      if (op == opTEX && prog.major == 1) then legStage
      else
        let found := (List.range inst.operands.size).findSome? fun i =>
          if i == 0 then none
          else
            let t := (inst.operands.getD i 0).toNat
            let rk := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType t) prog.isVs
            if rk == 10 && d3dbcDecodeRegisterIndex t < 16 then some (d3dbcDecodeRegisterIndex t)
            else none
        found.getD 0
    let cFn := fun l =>
      if op == opTEX && prog.major == 1 && prog.minor < 4 then readRegSym prog decls ir env (6, sIdx) none l
      else src 1 l
    if op == opTEX then
      let effCtrl := if prog.major < 2 then 0 else inst.controls
      match effCtrl with
      | 0 => smp sIdx .plain cFn none none none
      | 1 => smp sIdx .project cFn none none none
      | 2 => smp sIdx .bias cFn (some (cFn 3)) none none
      | _ => none
    else if op == opTEXLDL then
      smp sIdx .lod cFn (some (cFn 3)) none none
    else
      smp sIdx .grad cFn none
        (some [src 3 0, src 3 1, src 3 2, src 3 3])
        (some [src 4 0, src 4 1, src 4 2, src 4 3])
  else none

private def prevAnchorOrDefault (prog : DecodedD3dbc) (decls : LowerDecls)
    (ir : IrModule) (env : LowerEnv) (rk : D3dRegKey) (l : Nat) : SymS :=
  match envGet env rk with
  | some vid => anchorSymLane ir vid l
  | none =>
    if rk.1 == 12 then .leaf (.i32 0)
    else if rk.1 == 14 then .leaf (.bool false)
    else if !prog.isVs && prog.major == 1 && rk.1 == 6 then
      match findInputIdByRegAndKind prog decls rk.1 rk.2 with
      | some iid => .leaf (.input iid l)
      | none => sUndef
    else if prog.isVs && rk.1 == 5 then
      .leaf (.f32 (if l == 3 then bitsOneF32 else bitsZeroF32))
    else .leaf (.f32 bitsZeroF32)

private def symDepth (decls : LowerDecls) : Nat :=
  max 28 (decls.inputMeta.length + 16)

private def isNonStepD3dbcOpcode (op : Nat) : Bool :=
  op == opNOP || op == opDCL || op == opDEF || op == opDEFI || op == opDEFB ||
  op == opLABEL || op == opCALL || op == opCALLNZ || op == opRET ||
  op == opENDLOOP || op == opENDREP || op == opELSE || op == opENDIF ||
  op == opTEXM3x3DIFF || op == kInternalCallBegin || op == kInternalCallEnd ||
  op == kInternalCallRet || op == 0xfffe || op == 0xfffd || op == 0xffff

private def checkStep (strict : Bool) (prog : DecodedD3dbc) (decls : LowerDecls)
    (ir : IrModule) (env : LowerEnv) (s : LowerStep) (readEnv : LowerEnv := env) :
    Except String (LowerEnv × List Nat) := do
  let sd := symDepth decls
  let inst ← match prog.insts[s.pc]? with
    | some i => .ok i
    | none => .error s!"step pc {s.pc} out of bounds"
  let op := inst.opcode
  if op == opNOP || op == opDCL || op == opDEF || op == opDEFI || op == opDEFB ||
     op == 0xfffe || op == 0xfffd || op == 0xffff then
    return (env, [])
  if op == opTEXM3x3DIFF then
    throw "TEXM3x3DIFF is unsupported"
  let legStage := min (d3dbcDecodeRegisterIndex (inst.operands.getD 0 0).toNat) 7
  let legBase := fun l => readRegSym prog decls ir readEnv (6, legStage) none l
  let legDot := .dot3 (legBase 0) (legBase 1) (legBase 2)
    (readSrcLaneSym prog decls ir readEnv inst 1 0)
    (readSrcLaneSym prog decls ir readEnv inst 1 1)
    (readSrcLaneSym prog decls ir readEnv inst 1 2)
  let prevLegTexm := fun l =>
    match env.legacyTexm with
    | some vid => anchorSymLane ir vid l
    | none => .leaf (.f32 bitsZeroF32)
  if op == opTEXM3x2PAD || op == opTEXM3x3PAD then
    let padLane := if op == opTEXM3x2PAD then 0 else if env.padCount % 2 == 0 then 0 else 1
    match s.legacyTexm with
    | none => throw s!"{op} at pc {s.pc} missing legacyTexm ValueId"
    | some tid =>
      for l in List.range 4 do
        let exp := if l == padLane then legDot else prevLegTexm l
        let act := symOfIrAt ir s.instBegin false sd tid l
        if !lowerSymEquiv exp act then
          throw s!"TEXM pad lane {l} mismatch at pc {s.pc}"
      let nextPad := if op == opTEXM3x3PAD then env.padCount + 1 else env.padCount
      return ({ env with legacyTexm := some tid, padCount := nextPad }, [])
  if op == opTEXM3x2DEPTH then
    match s.legacyTexm, s.writtenVal with
    | some tid, some dwid =>
      for l in List.range 4 do
        let exp := if l == 1 then legDot else prevLegTexm l
        let act := symOfIrAt ir s.instBegin false sd tid l
        if !lowerSymEquiv exp act then
          throw s!"TEXM3x2DEPTH texm lane {l} mismatch at pc {s.pc}"
      let tx := prevLegTexm 0
      let ty := legDot
      let isZero := .bin (.fcmp .oeq) ty (.leaf (.f32 bitsZeroF32))
      let ratio := .bin (.fbin .div false) tx ty
      let d := .tri .select isZero (.leaf (.f32 bitsOneF32)) (.un .fsat ratio)
      let expD := .un .fsat d
      for l in List.range 4 do
        let actD := symOfIrAt ir s.instBegin false sd dwid l
        if !lowerSymEquiv expD actD then
          throw s!"TEXM3x2DEPTH depth lane {l} mismatch at pc {s.pc}"
      return (envSet { env with legacyTexm := some tid } (9, 0) dwid, [])
    | _, _ => throw s!"TEXM3x2DEPTH at pc {s.pc} missing legacyTexm or writtenVal"
  if op == opTEXDEPTH then
    match s.writtenVal with
    | none => throw s!"TEXDEPTH at pc {s.pc} missing writtenVal"
    | some dwid =>
      let sx := readSrcLaneSym prog decls ir readEnv inst 0 0
      let sy := readSrcLaneSym prog decls ir readEnv inst 0 1
      let isZero := .bin (.fcmp .oeq) sy (.leaf (.f32 bitsZeroF32))
      let ratio := .bin (.fbin .div false) sx sy
      let d := .tri .select isZero (.leaf (.f32 bitsOneF32)) ratio
      let expD := .un .fsat d
      for l in List.range 4 do
        let actD := symOfIrAt ir s.instBegin false sd dwid l
        if !lowerSymEquiv expD actD then
          throw s!"TEXDEPTH depth lane {l} mismatch at pc {s.pc}"
      return (envSet env (9, 0) dwid, [])
  if op == opTEXKILL then
    let tok := inst.operands.getD 0 0
    let rk := resolveReg prog tok
    let rawMask := d3dbcDecodeWriteMask tok.toNat
    let effMask := Dxmt9Semantics.D3dbc.effectiveTexkillMask prog.major rawMask
    if effMask == 0 then return (env, [])
    let foundDisc := (List.range (s.instEnd - s.instBegin)).findSome? fun k =>
      let iid := s.instBegin + k
      match ir.insts[iid]? with
      | some ii => if ii.dead then none else match ii.payload with | .discard (some c) => some (iid, c) | _ => none
      | none => none
    match foundDisc with
    | none => throw s!"TEXKILL at pc {s.pc} missing Discard instruction"
    | some (discId, cid) =>
      let expCond := (List.range 4).foldl (fun acc l =>
        if (effMask &&& (1 <<< l)) == 0 then acc
        else
          let lt := .bin (.fcmp .olt) (readRegSym prog decls ir readEnv rk none l) (.leaf (.f32 bitsZeroF32))
          match acc with
          | none => some lt
          | some prev => some (.bin .bOr prev lt)) none
      match expCond with
      | none => return (env, [])
      | some ec =>
        let act := symOfIrAt ir s.instBegin false sd cid 0
        if !lowerSymEquiv ec act then
          throw s!"TEXKILL condition mismatch at pc {s.pc}"
        return (env, [discId])
  if op == opSETP then
    let dstTok := inst.operands.getD 0 0
    let rk := resolveReg prog dstTok
    if rk.1 != 14 then throw s!"SETP at pc {s.pc} requires predicate destination"
    let rawMask := d3dbcDecodeWriteMask dstTok.toNat
    if rawMask == 0 then return (env, [])
    match s.writtenVal with
    | none => throw s!"SETP at pc {s.pc} missing writtenVal"
    | some wid =>
      for l in List.range 4 do
        if (rawMask &&& (1 <<< l)) != 0 then
          let expL :=
            if inst.operands.size >= 3 then
              .bin (cmpOpOfControls inst.controls)
                (readSrcLaneSym prog decls ir readEnv inst 1 l)
                (readSrcLaneSym prog decls ir readEnv inst 2 l)
            else
              .bin (.fcmp .une) (readSrcLaneSym prog decls ir readEnv inst 1 l) (.leaf (.f32 bitsZeroF32))
          let actL := symOfIrAt ir s.instBegin false sd wid l
          if !lowerSymEquiv expL actL then
            throw s!"SETP lane {l} mismatch at pc {s.pc}"
        else
          let expPrev := prevAnchorOrDefault prog decls ir env rk l
          let actL := symOfIrAt ir s.instBegin false sd wid l
          if !lowerSymEquiv expPrev actL then
            throw s!"SETP preserved lane {l} mismatch at pc {s.pc}"
      return (envSet env rk wid, [])
  if !d3dbcSsaOpcodeWritesFirstOperand op then
    return (env, [])
  let dstTok := inst.operands.getD 0 0
  let dstRk := resolveReg prog dstTok
  let effMask := d3dbcResolveEffectiveWriteMask (d3dbcDecodeWriteMask dstTok.toNat) dstRk.1 dstRk.2
  if effMask == 0 then return (env, [])
  let dstRel := evalRelAddrSym prog decls ir readEnv inst 0
  let dstIsScratch := (findScratchByKind decls dstRk.1).isSome || dstRel.isSome
  let shiftOpt := if !prog.isVs && prog.major == 1 then ps1ShiftBits ((dstTok.toNat >>> 24) &&& 0xf) else none
  let satDst := ((d3dbcDecodeDestModifier dstTok.toNat) &&& 0x1) != 0
  let wrapFinal := fun (coreL : SymS) (l : Nat) =>
    let shifted := match shiftOpt with
      | some sb => .bin (.fbin .mul false) coreL (.leaf (.f32 sb))
      | none => coreL
    let satted := if satDst then .un .fsat shifted else shifted
    if inst.predicated && inst.predicateToken != 0 then
      let pm := readPredVecLaneSym prog ir readEnv inst.predicateToken l
      let prev := readRegSym prog decls ir readEnv dstRk dstRel l
      .tri .select pm satted prev
    else satted
  if dstRk.1 == 12 then
    match s.writtenVal with
    | none => throw s!"Loop write at pc {s.pc} missing writtenVal"
    | some wid =>
      match expectedOpCoreLane strict prog decls ir readEnv inst 0 with
      | none => throw s!"unsupported Loop write op {op} at pc {s.pc}"
      | some core0 =>
        let exp := .un .fpToSi (.un .fround (wrapFinal core0 0))
        let act := symOfIrAt ir s.instBegin false sd wid 0
        if !lowerSymEquiv exp act then
          throw s!"Loop write mismatch at pc {s.pc}"
        return (envSet env (12, 0) wid, [])
  if dstRk.1 == 3 then
    match s.writtenVal with
    | none => throw s!"Address write at pc {s.pc} missing writtenVal"
    | some wid =>
      let roundOp : SymUnaryOp := if prog.major < 2 then .ffloor else .fround
      for l in List.range 4 do
        if (effMask &&& (1 <<< l)) != 0 then
          match expectedOpCoreLane strict prog decls ir readEnv inst l with
          | none => throw s!"unsupported Address write op {op} at pc {s.pc}"
          | some coreL =>
            let exp := .un roundOp (wrapFinal coreL l)
            let act := symOfIrAt ir s.instBegin false sd wid l
            if !lowerSymEquiv exp act then
              throw s!"Address write lane {l} mismatch at pc {s.pc}"
        else
          let expPrev := prevAnchorOrDefault prog decls ir env dstRk l
          let actL := symOfIrAt ir s.instBegin false sd wid l
          if !lowerSymEquiv expPrev actL then
            throw s!"Address preserved lane {l} mismatch at pc {s.pc}"
      return (envSet env dstRk wid, [])
  let effDstRk := if !prog.isVs && prog.major == 1 && dstRk.1 == 8 && dstRk.2 == 0 then (0, 0) else dstRk
  let mut env' := env
  if op == opTEXM3x2TEX then
    if let some tid := s.legacyTexm then
      for l in List.range 4 do
        let exp := if l == 1 then legDot else prevLegTexm l
        let act := symOfIrAt ir s.instBegin false sd tid l
        if !lowerSymEquiv exp act then
          throw s!"TEXM3x2TEX texm lane {l} mismatch at pc {s.pc}"
      env' := { env' with legacyTexm := some tid }
  else if op == opTEXM3x3 || op == opTEXM3x3TEX || op == opTEXM3x3SPEC || op == opTEXM3x3VSPEC then
    if let some tid := s.legacyTexm then
      for l in List.range 4 do
        let exp := if l == 2 then legDot else prevLegTexm l
        let act := symOfIrAt ir s.instBegin false sd tid l
        if !lowerSymEquiv exp act then
          throw s!"TEXM3x3* texm lane {l} mismatch at pc {s.pc}"
      env' := { env' with legacyTexm := some tid, padCount := 0 }
    else
      env' := { env' with padCount := 0 }
  let wantPs1Proj := (op == opTEXBEM || op == opTEXBEML) ||
    (op == opTEX && prog.major == 1 && prog.minor < 4)
  let wantBumpDelta := (op == opTEXBEM || op == opTEXBEML)
  for k in List.range (s.instEnd - s.instBegin) do
    if let some ii := ir.insts[s.instBegin + k]? then
      if !ii.dead then
        if let .sampleTex _ _ coord _ _ _ proj flip2D allowPs1Proj bumpDelta := ii.payload then
          if proj then
            throw s!"SampleTex projected must be false during D3DBC lowering at pc {s.pc}"
          if flip2D then
            throw s!"SampleTex flip2D must be false during D3DBC lowering at pc {s.pc}"
          if allowPs1Proj != wantPs1Proj then
            throw s!"SampleTex allowPs1StageProjection mismatch at pc {s.pc} (op {op})"
          if bumpDelta.isSome != wantBumpDelta then
            throw s!"SampleTex ps1BumpDelta presence mismatch at pc {s.pc} (op {op})"
          if let some bd := bumpDelta then
            for l in [2, 3] do
              if !lowerSymEquiv (legBase l) (symOfIrAt ir s.instBegin false sd coord l) then
                throw s!"TEXBEM base coord lane {l} mismatch at pc {s.pc}"
              if !lowerSymEquiv (.leaf (.f32 bitsZeroF32)) (symOfIrAt ir s.instBegin false sd bd l) then
                throw s!"TEXBEM bump delta lane {l} mismatch at pc {s.pc}"
  if dstIsScratch then
    let foundStore := (List.range (s.instEnd - s.instBegin)).findSome? fun k =>
      let iid := s.instBegin + k
      match ir.insts[iid]? with
      | some ii => if ii.dead then none else match ii.payload with | .storeScratch sid idx val m => some (iid, sid, idx, val, m) | _ => none
      | none => none
    match foundStore with
    | none => throw s!"scratch write at pc {s.pc} missing StoreScratch"
    | some (stId, _, _, valId, stMask) =>
      if stMask != effMask then throw s!"StoreScratch mask mismatch at pc {s.pc}"
      for l in List.range 4 do
        if (effMask &&& (1 <<< l)) != 0 then
          match expectedOpCoreLane strict prog decls ir readEnv inst l with
          | none => throw s!"unsupported op {op} at pc {s.pc}"
          | some coreL =>
            let exp := wrapFinal coreL l
            let act := symOfIrAt ir s.instBegin false sd valId l
            if !lowerSymEquiv exp act then
              throw s!"scratch value lane {l} mismatch at pc {s.pc} (op {op})"
      return (env', [stId])
  else
    match s.writtenVal with
    | none => throw s!"step at pc {s.pc} (op {op}) missing writtenVal"
    | some wid =>
      for l in List.range 4 do
        if (effMask &&& (1 <<< l)) != 0 then
          match expectedOpCoreLane strict prog decls ir readEnv inst l with
          | none => throw s!"unsupported op {op} at pc {s.pc}"
          | some coreL =>
            let exp := wrapFinal coreL l
            let act := symOfIrAt ir s.instBegin false sd wid l
            if !lowerSymEquiv exp act then
              throw s!"value lane {l} mismatch at pc {s.pc} (op {op})"
        else
          let expPrev := prevAnchorOrDefault prog decls ir env effDstRk l
          let actL := symOfIrAt ir s.instBegin false sd wid l
          if !lowerSymEquiv expPrev actL then
            throw s!"preserved lane {l} mismatch at pc {s.pc} (op {op})"
      return (envSet env' effDstRk wid, [])

/-- Independent `prescanLoopDirtyRegs` check matching `dxmt9_shader_ssa_lower.cpp`. -/
def prescanLoopDirtyRegs (prog : DecodedD3dbc) (decls : LowerDecls) (bodyStart : Nat) :
    List D3dRegKey :=
  let rec go : Nat → Nat → Nat → List D3dRegKey → List D3dRegKey
    | 0, _, _, acc => acc
    | fuel + 1, i, depth, acc =>
      match prog.insts[i]? with
      | none => acc
      | some inst =>
        let op := inst.opcode
        let depth' :=
          if op == opLOOP || op == opREP then depth + 1
          else if op == opENDLOOP || op == opENDREP then depth - 1
          else depth
        if (op == opENDLOOP || op == opENDREP) && depth == 1 then acc
        else
          let addKey := fun (xs : List D3dRegKey) (rk : D3dRegKey) =>
            if xs.contains rk then xs else rk :: xs
          let acc1 := if op == opLOOP then addKey acc (12, 0) else acc
          let acc2 :=
            if d3dbcSsaOpcodeWritesFirstOperand op && inst.operands.size > 0 then
              let rk := resolveReg prog (inst.operands.getD 0 0)
              if (findScratchByKind decls rk.1).isSome || rk.1 == 2 || rk.1 == 7 || rk.1 == 11 then
                acc1
              else
                let a := addKey acc1 rk
                if !prog.isVs && prog.major == 1 && rk.1 == 8 && rk.2 == 0 then
                  addKey a (0, 0)
                else a
            else acc1
          let acc3 :=
            if op == opTEXDEPTH || op == opTEXM3x2DEPTH then addKey acc2 (9, 0) else acc2
          go fuel (i + 1) depth' acc3
  go (prog.insts.size + 1) bodyStart 1 []

private def checkEpilogueOutputs (prog : DecodedD3dbc) (decls : LowerDecls)
    (ir : IrModule) (env : LowerEnv) (bid epilogueInstBegin : Nat) : Except String (List Nat) := do
  let sd := symDepth decls
  let bb ← match ir.blocks[bid]? with
    | some b => .ok b
    | none => .error s!"epilogue block {bid} out of bounds"
  let stores := bb.insts.filterMap fun id =>
    match ir.insts[id]? with
    | some ii => if ii.dead then none else match ii.payload with | .storeOutput oid vid => some (id, oid, vid) | _ => none
    | none => none
  if stores.length != decls.outputMeta.length then
    throw s!"epilogue StoreOutput count mismatch at block {bid}"
  for (_, oid, vid) in stores do
    let om ← match decls.outputMeta.find? fun m => m.outId == oid with
      | some m => .ok m
      | none => .error s!"missing outputMeta for oid {oid}"
    let (rk, readIdx) :=
      if !prog.isVs && prog.major == 1 && om.semanticOrd == 1 && om.regIdx == 0 then (0, 0)
      else (om.originKindOrd, om.regIdx)
    let needsSat :=
      if prog.isVs then prog.major < 3 && (om.semanticOrd == 1 || om.semanticOrd == 4 || om.semanticOrd == 5)
      else prog.major == 1 && om.semanticOrd == 1
    let srcSym := fun l =>
      match findScratchByKind decls rk with
      | some sid => .scratchLoad sid 0 (.leaf (.i32 (UInt32.ofNat readIdx))) l
      | none =>
        match envGet env (rk, readIdx) with
        | some v => anchorSymLane ir v l
        | none => .leaf (.f32 (if l == 3 && om.semanticOrd == 0 then bitsOneF32 else bitsZeroF32))
    let laneCnt := if om.lanes == 1 then 1 else 4
    for l in List.range laneCnt do
      let exp := if needsSat then .un .fsat (srcSym l) else srcSym l
      let act := symOfIrAt ir epilogueInstBegin false sd vid l
      if !lowerSymEquiv exp act then
        throw s!"epilogue output {oid} lane {l} mismatch at block {bid}"
  pure (stores.map (·.1))

private def applyRegMap (base : LowerEnv) (m : List (Nat × Nat × Nat)) : LowerEnv :=
  m.foldl (fun e (rk, ri, vid) => envSet e (rk, ri) vid) base

private def checkLoopCountClamp (ir : IrModule) (countVal : Nat) : Bool :=
  match ir.insts[countVal]? with
  | some { payload := .ternaryOp .select isOver maxI nonNeg, .. } =>
    match ir.insts[maxI]?, ir.insts[isOver]?, ir.insts[nonNeg]? with
    | some { payload := .constInt w, .. },
      some { payload := .binaryOp .gt nn1 maxI1, .. },
      some { payload := .ternaryOp .select isNeg zeroI rawC, .. } =>
      let _ := rawC
      w == UInt32.ofNat (clampD3d9LoopCount 255) &&
      nn1 == nonNeg && maxI1 == maxI &&
      match ir.insts[isNeg]?, ir.insts[zeroI]? with
      | some { payload := .binaryOp .lt rc1 z1, .. },
        some { payload := .constInt zw, .. } =>
        zw == 0 && z1 == zeroI && rc1 == rawC
      | _, _ => false
    | _, _, _ => false
  | _ => false

private def readConstIntScalarSym (decls : LowerDecls) (idx lane : Nat) : SymS :=
  match lookupDefInt4 decls.defInts idx with
  | some (x, y, z, w) => .leaf (.i32 ([x, y, z, w].getD (lane &&& 3) 0))
  | none => .leaf (.constInt idx (lane &&& 3))

private def checkPhiIncomingMatch (_prog : DecodedD3dbc) (_decls : LowerDecls)
    (ir : IrModule) (targetBlock phiId : Nat)
    (expectedEdges : List (Nat × (Nat → SymS))) (laneCnt : Nat) : Except String Unit := do
  let bb ← match ir.blocks[targetBlock]? with
    | some b => .ok b
    | none => .error s!"phi target block {targetBlock} out of bounds"
  if !bb.insts.contains phiId then
    throw s!"Phi {phiId} not placed in block {targetBlock}"
  match ir.insts[phiId]? with
  | some { payload := .phi incoming, .. } =>
    if incoming.length != expectedEdges.length then
      throw s!"Phi {phiId} in block {targetBlock} incoming count mismatch ({incoming.length} vs {expectedEdges.length})"
    for (predBb, expFn) in expectedEdges do
      match incoming.find? fun e => e.1 == predBb with
      | none => throw s!"Phi {phiId} in block {targetBlock} missing predecessor block {predBb}"
      | some (_, inVal) =>
        for l in List.range laneCnt do
          let expS := expFn l
          let actS := anchorSymLane ir inVal l
          if !lowerSymEquiv expS actS then
            throw s!"Phi {phiId} lane {l} mismatch from pred {predBb} in block {targetBlock}"
  | _ => throw s!"ValueId {phiId} in block {targetBlock} is not a Phi"

private def checkMergeEdgesAgainstPhis (prog : DecodedD3dbc) (decls : LowerDecls)
    (ir : IrModule) (targetBlock : Nat) (edges : List (Nat × LowerEnv))
    (mergeMap : List (Nat × Nat × Nat)) : Except String Unit := do
  if edges.isEmpty then throw s!"merge target block {targetBlock} has zero incoming edges"
  for (rk, ri, vid) in mergeMap do
    if vid >= ir.insts.size then
      throw s!"merge map ValueId {vid} out of bounds"
    if rk == 15 && ri == 0xff00 then
      continue
    let laneCnt := if rk == 12 then 1 else 4
    match edges with
    | [] => throw s!"merge target block {targetBlock} has zero incoming edges"
    | [(_, e0)] =>
      for l in List.range laneCnt do
        let expS := prevAnchorOrDefault prog decls ir e0 (rk, ri) l
        let actS := anchorSymLane ir vid l
        if !lowerSymEquiv expS actS then
          throw s!"single-edge merge ({rk},{ri}) lane {l} mismatch at block {targetBlock}"
    | _ =>
      let expEdges := edges.map fun (pb, eEnv) =>
        (pb, fun l => prevAnchorOrDefault prog decls ir eEnv (rk, ri) l)
      let isTargetPhi :=
        match ir.blocks[targetBlock]?, ir.insts[vid]? with
        | some tbb, some { payload := .phi _, .. } => tbb.insts.contains vid
        | _, _ => false
      if isTargetPhi then
        checkPhiIncomingMatch prog decls ir targetBlock vid expEdges laneCnt
      else
        for (pb, expFn) in expEdges do
          for l in List.range laneCnt do
            let expS := expFn l
            let actS := anchorSymLane ir vid l
            if !lowerSymEquiv expS actS then
              throw s!"folded merge ({rk},{ri}) lane {l} mismatch from pred {pb} at block {targetBlock}"

private def expectedIfCondSym (prog : DecodedD3dbc) (decls : LowerDecls)
    (ir : IrModule) (env : LowerEnv) (pc : Nat) (isPredGuard : Bool) : Except String SymS := do
  let inst ← match prog.insts[pc]? with
    | some i => .ok i
    | none => .error s!"if/pred pc {pc} out of bounds"
  if isPredGuard then
    return readPredVecLaneSym prog ir env inst.predicateToken 0
  let base ←
    if inst.opcode == opIF then
      let s := readSrcLaneSym prog decls ir env inst 0 0
      pure (.bin (.fcmp .une) s (.leaf (.f32 bitsZeroF32)))
    else if inst.opcode == opIFC then
      let s0 := readSrcLaneSym prog decls ir env inst 0 0
      let s1 := readSrcLaneSym prog decls ir env inst 1 0
      pure (.bin (cmpOpOfControls inst.controls) s0 s1)
    else
      throw s!"ifNode pc {pc} has unexpected opcode {inst.opcode}"
  if inst.predicated then
    pure (.bin .bAnd (readPredVecLaneSym prog ir env inst.predicateToken 0) base)
  else
    pure base

private def expectedBreakCondSym (prog : DecodedD3dbc) (decls : LowerDecls)
    (ir : IrModule) (env : LowerEnv) (pc : Nat) : Except String SymS := do
  let inst ← match prog.insts[pc]? with
    | some i => .ok i
    | none => .error s!"break pc {pc} out of bounds"
  let base ←
    if inst.opcode == opBREAK then
      pure (readPredVecLaneSym prog ir env inst.predicateToken 0)
    else if inst.opcode == opBREAKP then
      let tok := inst.operands.getD 0 0
      let rk := resolveReg prog tok
      if rk.1 == 14 then pure (readPredVecLaneSym prog ir env tok 0)
      else pure (.bin (.fcmp .une) (readSrcLaneSym prog decls ir env inst 0 0) (.leaf (.f32 bitsZeroF32)))
    else if inst.opcode == opBREAKC then
      pure (.bin (cmpOpOfControls inst.controls)
        (readSrcLaneSym prog decls ir env inst 0 0)
        (readSrcLaneSym prog decls ir env inst 1 0))
    else
      throw s!"breakNode pc {pc} has unexpected opcode {inst.opcode}"
  if inst.predicated && inst.opcode != opBREAK then
    pure (.bin .bAnd (readPredVecLaneSym prog ir env inst.predicateToken 0) base)
  else
    pure base

private structure RegionOut where
  env : LowerEnv
  terminated : Bool
  lastBlock : Option Nat
  breakEdges : List (Nat × LowerEnv)
  retEdges : List (Nat × LowerEnv)
  coveredPcs : List Nat := []
  allowedSideEffects : List Nat := []

private def lowerNonPhiOperands : IrPayload → List Nat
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

private def irTermSuccs : IrTerm → List Nat
  | .ret => []
  | .br t => [t]
  | .condBr _ t e => [t, e]

private def lowerReachAux (ir : IrModule) : Nat → List Nat → Array Bool → Array Bool
  | 0, _, vis => vis
  | _, [], vis => vis
  | fuel + 1, b :: rest, vis =>
    match ir.blocks[b]? with
    | none => lowerReachAux ir fuel rest vis
    | some bb =>
      let n := ir.blocks.size
      let (vis', work') := (irTermSuccs bb.term).foldl
        (fun (acc : Array Bool × List Nat) s =>
          if s < n && !(acc.1.getD s false) then
            (acc.1.setIfInBounds s true, s :: acc.2)
          else acc)
        (vis, rest)
      lowerReachAux ir fuel work' vis'

private def lowerComputeReachable (ir : IrModule) : Array Bool :=
  let n := ir.blocks.size
  let vis := Array.replicate n false
  if n == 0 then vis else lowerReachAux ir (n + 1) [0] (vis.setIfInBounds 0 true)

private def listIntersectNat (a b : List Nat) : List Nat :=
  a.filter fun x => b.contains x

private def computeLowerDomAux (n : Nat) (preds : Array (List Nat)) (reach : Array Bool) :
    Nat → Array (List Nat) → Array (List Nat)
  | 0, dom => dom
  | fuel + 1, dom =>
    let (dom', changed) := (List.range n).foldl (fun (acc : Array (List Nat) × Bool) b =>
      if b == 0 || !(reach.getD b false) then acc
      else
        let ps := (preds.getD b []).filter fun p => reach.getD p false
        let newDom := match ps with
          | [] => [b]
          | p0 :: pRest =>
            let inter := pRest.foldl (fun d p => listIntersectNat d (acc.1.getD p [])) (acc.1.getD p0 [])
            let filtered := (acc.1.getD b []).filter fun x => x == b || inter.contains x
            if filtered.contains b then filtered else b :: filtered
        if newDom.length != (acc.1.getD b []).length then
          (acc.1.setIfInBounds b newDom, true)
        else acc) (dom, false)
    if changed then computeLowerDomAux n preds reach fuel dom' else dom'

private def computeLowerDominators (ir : IrModule) (reach : Array Bool) : Array (List Nat) :=
  let n := ir.blocks.size
  let allReach := (List.range n).filter fun b => reach.getD b false
  let preds := (List.range n).foldl (fun (acc : Array (List Nat)) p =>
    if !(reach.getD p false) then acc
    else match ir.blocks[p]? with
      | none => acc
      | some pbb =>
        (irTermSuccs pbb.term).foldl (fun a s =>
          if s < n then a.setIfInBounds s (p :: a.getD s []) else a) acc)
    (Array.replicate n [])
  let init := (List.range n).foldl (fun (acc : Array (List Nat)) b =>
    if b == 0 then acc.setIfInBounds 0 [0]
    else if reach.getD b false then acc.setIfInBounds b allReach
    else acc) (Array.replicate n [])
  computeLowerDomAux n preds reach (n * n + 1) init

private def checkLowerInstTypeWf (ir : IrModule) (inst : IrInst) : Except String Unit := do
  match inst.payload with
  | .sampleTex _ _ _ _ _ _ _ _ _ _ =>
    if inst.ty.scalar != .float32 || inst.ty.lanes != 4 then
      throw s!"SampleTex result {inst.result} must be f32x4"
  | .binaryOp op lhs _ =>
    let lhsSc := (ir.insts[lhs]?.map (·.ty.scalar)).getD .float32
    let isInt := lhsSc == .int32 || lhsSc == .uint32
    match op with
    | .eq | .ne | .lt | .le | .gt | .ge | .and | .or =>
      if inst.ty.scalar != .bool then
        throw s!"comparison/bool binaryOp {inst.result} must return bool"
    | .dp2 | .dp3 | .dp4 =>
      if !inst.ty.scalar.isFloat || inst.ty.lanes != 1 then
        throw s!"dot binaryOp {inst.result} must return scalar float"
    | .crs =>
      if !inst.ty.scalar.isFloat || inst.ty.lanes != 4 then
        throw s!"cross binaryOp {inst.result} must return float4"
    | .slt | .sge | .pow | .div =>
      if !inst.ty.scalar.isFloat then
        throw s!"float binaryOp {inst.result} must return float"
    | .bitAnd | .shr =>
      if inst.ty.scalar != .int32 && inst.ty.scalar != .uint32 then
        throw s!"bitwise binaryOp {inst.result} must return int/uint"
    | .add | .sub | .mul | .min | .max =>
      if isInt then
        if inst.ty.scalar != lhsSc then
          throw s!"int binaryOp {inst.result} result scalar mismatch"
      else if !inst.ty.scalar.isFloat then
        throw s!"float binaryOp {inst.result} must return float"
  | _ => pure ()

private def validateIrWellFormed (ir : IrModule) : Except String Unit := do
  if ir.blocks.isEmpty then throw "ir has no blocks"
  let mut instToBlock : Array (Option Nat) := Array.replicate ir.insts.size none
  let mut instPos : Array (Option Nat) := Array.replicate ir.insts.size none
  for b in List.range ir.blocks.size do
    match ir.blocks[b]? with
    | none => throw s!"missing ir block {b}"
    | some bb =>
      if bb.id != b then throw s!"ir block id mismatch at {b}"
      let mut seenNonPhi := false
      let mut pos := 0
      for idx in bb.insts do
        match ir.insts[idx]? with
        | none => throw s!"ir block {b} inst {idx} out of bounds"
        | some inst =>
          if inst.result != idx then
            throw s!"ir inst {idx} has mismatched result id {inst.result}"
          if instToBlock[idx]?.join.isSome then
            throw s!"ir inst {idx} placed in multiple blocks"
          instToBlock := instToBlock.set! idx (some b)
          instPos := instPos.set! idx (some pos)
          if !inst.dead then
            match inst.payload with
            | .phi _ =>
              if b == 0 then throw s!"entry block 0 contains live phi {idx}"
              if seenNonPhi then throw s!"ir block {b} phi {idx} after non-phi"
            | _ => seenNonPhi := true
          pos := pos + 1
  for idx in List.range ir.insts.size do
    if let some inst := ir.insts[idx]? then
      if !inst.dead then
        if instToBlock[idx]?.join.isNone then
          throw s!"live ir inst {idx} is not placed in any block"
        checkLowerInstTypeWf ir inst
  let reach := lowerComputeReachable ir
  let dom := computeLowerDominators ir reach
  let dominates := fun (defB useB : Nat) => (dom.getD useB []).contains defB
  for b in List.range ir.blocks.size do
    match ir.blocks[b]? with
    | none => pure ()
    | some bb =>
      let bReach := reach.getD b false
      let mut pos := 0
      for idx in bb.insts do
        if let some inst := ir.insts[idx]? then
          if !inst.dead then
            match inst.payload with
            | .phi incoming =>
              for (pred, val) in incoming do
                match ir.blocks[pred]? with
                | none => throw s!"phi {idx} pred block {pred} out of bounds"
                | some pbb =>
                  if !(irTermSuccs pbb.term).contains b then
                    throw s!"phi {idx} pred {pred} does not branch to block {b}"
                match ir.insts[val]? with
                | none => throw s!"phi {idx} incoming val {val} out of bounds"
                | some vInst =>
                  if vInst.dead then throw s!"phi {idx} incoming val {val} is dead"
                  if bReach && reach.getD pred false then
                    match instToBlock[val]?.join with
                    | none => throw s!"phi {idx} incoming val {val} unplaced"
                    | some vb =>
                      if !dominates vb pred then
                        throw s!"phi {idx} incoming val {val} in block {vb} does not dominate pred {pred}"
            | pay =>
              for u in lowerNonPhiOperands pay do
                match ir.insts[u]? with
                | none => throw s!"ir inst {idx} operand {u} out of bounds"
                | some uInst =>
                  if uInst.dead then throw s!"ir inst {idx} references dead operand {u}"
                  match instToBlock[u]?.join with
                  | none => throw s!"ir inst {idx} operand {u} is unplaced"
                  | some ub =>
                    if ub == b then
                      match instPos[u]?.join with
                      | some up =>
                        if up >= pos then
                          throw s!"ir block {b} intra-block use-before-def: {idx} uses {u}"
                      | none => throw s!"ir block {b} missing pos for {u}"
                    else if bReach && !dominates ub b then
                      throw s!"ir inst {idx} in block {b} operand {u} in block {ub} does not dominate use"
        pos := pos + 1
      match bb.term with
      | .ret => pure ()
      | .br t =>
        if t >= ir.blocks.size then throw s!"ir block {b} br target {t} out of bounds"
      | .condBr c t e =>
        if t >= ir.blocks.size || e >= ir.blocks.size then
          throw s!"ir block {b} condBr target out of bounds"
        match ir.insts[c]? with
        | none => throw s!"ir block {b} condBr cond {c} out of bounds"
        | some cInst =>
          if cInst.dead then throw s!"ir block {b} condBr cond {c} is dead"
          match instToBlock[c]?.join with
          | none => throw s!"ir block {b} condBr cond {c} is unplaced"
          | some cb =>
            if bReach && !dominates cb b then
              throw s!"ir block {b} condBr cond {c} in block {cb} does not dominate block {b}"

private def firstBlockOfNodes : List LowerTraceNode → Option Nat
  | .block bid _ :: _ => some bid
  | .ifNode _ condBlk _ _ _ _ _ _ _ _ _ _ _ :: _ => some condBlk
  | .loopNode _ preheader _ _ _ _ _ _ _ _ _ _ _ :: _ => some preheader
  | .breakNode _ predBlk _ _ condBlkOpt _ :: _ => some (condBlkOpt.getD predBlk)
  | .callNode _ entry _ _ _ _ :: _ => some entry
  | .callRetNode _ predBlk _ :: _ => some predBlk
  | .retNode _ blk _ _ :: _ => some blk
  | .deadSkip _ _ :: rest => firstBlockOfNodes rest
  | [] => none

private def checkLowerNodes (strict : Bool) (prog : DecodedD3dbc) (decls : LowerDecls)
    (ir : IrModule) : Nat → LowerEnv → Option Nat → List LowerTraceNode → Except String RegionOut
  | 0, _, _, _ => .error "lower trace nesting fuel exhausted"
  | _, env, lastBlk, [] =>
    .ok { env := env, terminated := false, lastBlock := lastBlk, breakEdges := [], retEdges := [] }
  | fuel + 1, env, _lastBlk, node :: rest => do
    let sd := symDepth decls
    let out : RegionOut ← match node with
      | .deadSkip _ _ =>
        throw "DEAD_SKIP encountered in reachable non-terminated position"
      | .block bid steps =>
        let (e', _, blkPcs, blkSide) ← steps.foldlM (fun (curEnv, prevPrePairEnv, pcs, se) s => do
          let isPs1 := !prog.isVs && prog.major == 1
          let isCoissue :=
            match prog.insts[s.pc]? with
            | some inst => isPs1 && inst.coissue
            | none => false
          let readEnv := if isCoissue then prevPrePairEnv.getD curEnv else curEnv
          let (nextEnv, stepSe) ← checkStep strict prog decls ir curEnv s readEnv
          let nextPrePair :=
            if !isPs1 || isCoissue then none else some curEnv
          pure (nextEnv, nextPrePair, s.pc :: pcs, stepSe ++ se)) (env, (none : Option LowerEnv), [], [])
        match rest with
        | .block nextB _ :: _ =>
          if bid != nextB then
            if ir.blocks[bid]?.map (·.term) != some (.br nextB) then
              throw s!"block {bid} missing br to sequential block {nextB}"
        | _ => pure ()
        pure { env := e', terminated := false, lastBlock := some bid,
               breakEdges := [], retEdges := [], coveredPcs := blkPcs, allowedSideEffects := blkSide }
      | .retNode pc blk isEp epInstBegin =>
        if ir.blocks[blk]?.map (·.term) != some .ret then
          throw s!"retNode block {blk} terminator must be ret"
        let epSe ← if isEp then checkEpilogueOutputs prog decls ir env blk epInstBegin else pure []
        let rPcs :=
          if !isEp && pc < prog.insts.size then [pc]
          else if prog.insts[pc]?.map (·.opcode) == some opRET then [pc]
          else []
        pure { env := env, terminated := true, lastBlock := some blk,
               breakEdges := [], retEdges := [], coveredPcs := rPcs, allowedSideEffects := epSe }
      | .callRetNode _ predBlk exitBlk =>
        if ir.blocks[predBlk]?.map (·.term) != some (.br exitBlk) then
          throw s!"callRetNode block {predBlk} terminator must br to {exitBlk}"
        pure { env := env, terminated := true, lastBlock := some predBlk,
               breakEdges := [], retEdges := [(predBlk, env)] }
      | .breakNode pc predBlk exitBlk condOpt condBlkOpt condInstBegin => do
        if ir.blocks[predBlk]?.map (·.term) != some (.br exitBlk) then
          throw s!"BREAK at pc {pc} pred block {predBlk} terminator must br to {exitBlk}"
        match condOpt, condBlkOpt with
        | some cv, some cb =>
          match ir.blocks[cb]? with
          | some { term := .condBr termCond tBlk contBlk, .. } =>
            if termCond != cv || tBlk != predBlk then
              throw s!"BREAK at pc {pc} condBr mismatch at block {cb}"
            if let some nextB := firstBlockOfNodes rest then
              if contBlk != nextB then
                throw s!"BREAK at pc {pc} condBr fallthrough {contBlk} != {nextB}"
          | _ => throw s!"BREAK at pc {pc} block {cb} missing condBr"
          let expCond ← expectedBreakCondSym prog decls ir env pc
          let actCond := symOfIrAt ir condInstBegin false sd cv 0
          if !lowerSymEquiv expCond actCond then
            throw s!"BREAK condition mismatch at pc {pc}"
          pure { env := env, terminated := false, lastBlock := some cb,
                 breakEdges := [(predBlk, env)], retEdges := [], coveredPcs := [pc] }
        | none, _ =>
          pure { env := env, terminated := true, lastBlock := some predBlk,
                 breakEdges := [(predBlk, env)], retEdges := [], coveredPcs := [pc] }
        | some _, none => throw s!"BREAK at pc {pc} missing condBlock"
      | .callNode _ entry callBody callExit exitMap body => do
        if ir.blocks[entry]?.map (·.term) != some (.br callBody) then
          throw s!"CALL entry block {entry} terminator must br to {callBody}"
        if let some b0 := firstBlockOfNodes body then
          if b0 != callBody then
            throw s!"CALL body first block {b0} != callBody {callBody}"
        let savedAL := envGet env (12, 0)
        let inner ← checkLowerNodes strict prog decls ir fuel env (some callBody) body
        let retEdges := inner.retEdges ++
          (if !inner.terminated then [(inner.lastBlock.getD callBody, inner.env)] else [])
        match callExit with
        | none =>
          pure { env := inner.env, terminated := true, lastBlock := inner.lastBlock,
                 breakEdges := inner.breakEdges, retEdges := [],
                 coveredPcs := inner.coveredPcs, allowedSideEffects := inner.allowedSideEffects }
        | some ce =>
          if !inner.terminated then
            let tailB := inner.lastBlock.getD callBody
            if ir.blocks[tailB]?.map (·.term) != some (.br ce) then
              throw s!"CALL tail block {tailB} terminator must br to callExit {ce}"
          checkMergeEdgesAgainstPhis prog decls ir ce retEdges exitMap
          let merged := applyRegMap inner.env exitMap
          let restored := match savedAL with
            | some v => envSet merged (12, 0) v
            | none => envErase merged (12, 0)
          pure { env := restored, terminated := false, lastBlock := some ce,
                 breakEdges := inner.breakEdges, retEdges := [],
                 coveredPcs := inner.coveredPcs, allowedSideEffects := inner.allowedSideEffects }
      | .ifNode pc condBlk condVal condInstBegin mergeBlk thenExit elseIncoming
          thenTerm elseTerm isPredGuard thenBody elseBody mergeMap => do
        let hasElse := !isPredGuard && !elseBody.isEmpty
        match ir.blocks[condBlk]? with
        | some { term := .condBr termCond tBlk eBlk, .. } =>
          if termCond != condVal then
            throw s!"IF at pc {pc} condBr condition mismatch at block {condBlk}"
          if let some te := thenExit then
            if tBlk != te then
              throw s!"IF at pc {pc} condBr then target {tBlk} != {te}"
            if let some tb0 := firstBlockOfNodes thenBody then
              if tb0 != te then
                throw s!"IF at pc {pc} thenBody first block {tb0} != {te}"
          if hasElse then
            match elseIncoming with
            | some ee =>
              if eBlk != ee then
                throw s!"IF at pc {pc} condBr else target {eBlk} != {ee}"
              if let some eb0 := firstBlockOfNodes elseBody then
                if eb0 != ee then
                  throw s!"IF at pc {pc} elseBody first block {eb0} != {ee}"
            | none => throw s!"IF at pc {pc} missing else entry block"
          else
            match mergeBlk with
            | some mb =>
              if eBlk != mb then
                throw s!"IF at pc {pc} condBr false target {eBlk} != merge {mb}"
            | none => throw s!"IF at pc {pc} missing mergeBlock for no-else branch"
        | _ => throw s!"IF at pc {pc} block {condBlk} missing condBr"
        let expCond ← expectedIfCondSym prog decls ir env pc isPredGuard
        let actCond := symOfIrAt ir condInstBegin false sd condVal 0
        if !lowerSymEquiv expCond actCond then
          throw s!"IF condition mismatch at pc {pc}"
        let tOut ← checkLowerNodes strict prog decls ir fuel env thenExit thenBody
        let eOut ← checkLowerNodes strict prog decls ir fuel env elseIncoming elseBody
        let allBreaks := tOut.breakEdges ++ eOut.breakEdges
        let allRets := tOut.retEdges ++ eOut.retEdges
        let allPcs := pc :: (tOut.coveredPcs ++ eOut.coveredPcs)
        let allSe := tOut.allowedSideEffects ++ eOut.allowedSideEffects
        if thenTerm && elseTerm && mergeBlk.isNone then
          pure { env := env, terminated := true, lastBlock := none,
                 breakEdges := allBreaks, retEdges := allRets,
                 coveredPcs := allPcs, allowedSideEffects := allSe }
        else
          match mergeBlk with
          | none => throw s!"IF at pc {pc} missing mergeBlock"
          | some mb =>
            if !tOut.terminated then
              let tB := tOut.lastBlock.getD (thenExit.getD condBlk)
              if ir.blocks[tB]?.map (·.term) != some (.br mb) then
                throw s!"IF at pc {pc} then exit block {tB} terminator must br to merge {mb}"
            if hasElse && !eOut.terminated then
              let eB := eOut.lastBlock.getD (elseIncoming.getD condBlk)
              if ir.blocks[eB]?.map (·.term) != some (.br mb) then
                throw s!"IF at pc {pc} else exit block {eB} terminator must br to merge {mb}"
            if isPredGuard && tOut.terminated then
              pure { env := env, terminated := false, lastBlock := some mb,
                     breakEdges := allBreaks, retEdges := allRets,
                     coveredPcs := allPcs, allowedSideEffects := allSe }
            else
              let tEdge := if !tOut.terminated then [(tOut.lastBlock.getD (thenExit.getD condBlk), tOut.env)] else []
              let eEdge := if !eOut.terminated then [(eOut.lastBlock.getD (elseIncoming.getD condBlk), eOut.env)] else []
              let mEdges := tEdge ++ eEdge
              checkMergeEdgesAgainstPhis prog decls ir mb mEdges mergeMap
              let base := if !tOut.terminated && eOut.terminated then tOut.env
                          else if tOut.terminated && !eOut.terminated then eOut.env
                          else env
              pure { env := applyRegMap base mergeMap, terminated := false,
                     lastBlock := some mb, breakEdges := allBreaks, retEdges := allRets,
                     coveredPcs := allPcs, allowedSideEffects := allSe }
      | .loopNode pc preheader header exitBlk iterPhi aLPhi countVal condInstBegin
          isLoop latch dirtyPhis exitMap body => do
        if ir.blocks[preheader]?.map (·.term) != some (.br header) then
          throw s!"loop at pc {pc} preheader {preheader} terminator must br to header {header}"
        let inst ← match prog.insts[pc]? with
          | some i => .ok i
          | none => .error s!"loop pc {pc} out of bounds"
        let countTokIdx := if isLoop && inst.operands.size > 1 then 1 else 0
        let countRegIdx := d3dbcDecodeRegisterIndex (inst.operands.getD countTokIdx 0).toNat
        let expDirty := prescanLoopDirtyRegs prog decls (pc + 1)
        for rk in expDirty do
          if isLoop && rk == (12, 0) then
            if aLPhi.isNone then throw s!"loop at pc {pc} missing aL header Phi"
          else if !(dirtyPhis.any fun e => e.1 == rk.1 && e.2.1 == rk.2) then
            throw s!"loop at pc {pc} missing header Phi for dirty reg ({rk.1}, {rk.2})"
        if !checkLoopCountClamp ir countVal then
          throw s!"loop at pc {pc} missing [0, 255] count clamp"
        match ir.insts[countVal]? with
        | some { payload := .ternaryOp .select _ _ nonNeg, .. } =>
          match ir.insts[nonNeg]? with
          | some { payload := .ternaryOp .select _ _ rawC, .. } =>
            let expRC := readConstIntScalarSym decls countRegIdx 0
            let actRC := symOfIrAt ir condInstBegin false sd rawC 0
            if !lowerSymEquiv expRC actRC then
              throw s!"loop at pc {pc} count source mismatch"
          | _ => throw s!"loop at pc {pc} count nonNeg malformed"
        | _ => throw s!"loop at pc {pc} countVal malformed"
        match ir.blocks[header]? with
        | some { term := .condBr contCond bodyBlk termExit, .. } =>
          if termExit != exitBlk then
            throw s!"loop at pc {pc} header exitBlock mismatch"
          if let some b0 := firstBlockOfNodes body then
            if bodyBlk != b0 then
              throw s!"loop at pc {pc} header body target {bodyBlk} != {b0}"
          match ir.insts[contCond]? with
          | some { payload := .binaryOp .lt lhs rhs, .. } =>
            if lhs != iterPhi || rhs != countVal then
              throw s!"loop at pc {pc} header condition must compare iterPhi < countVal"
          | _ => throw s!"loop at pc {pc} header condition must be Lt"
        | _ => throw s!"loop at pc {pc} header missing condBr"
        match ir.blocks[header]?, ir.insts[iterPhi]? with
        | some hbb, some { payload := .phi iterInc, .. } =>
          if !hbb.insts.contains iterPhi then
            throw s!"loop at pc {pc} iterPhi not in header"
          match iterInc.find? fun e => e.1 == preheader with
          | some (_, pv) =>
            if !lowerSymEquiv (.leaf (.i32 0)) (anchorSymLane ir pv 0) then
              throw s!"loop at pc {pc} iterPhi preheader init must be 0"
          | none => throw s!"loop at pc {pc} iterPhi missing preheader"
          if let some lb := latch then
            match iterInc.find? fun e => e.1 == lb with
            | some (_, lv) =>
              match ir.insts[lv]? with
              | some { payload := .binaryOp .add a b, .. } =>
                if a != iterPhi || !lowerSymEquiv (.leaf (.i32 1)) (anchorSymLane ir b 0) then
                  throw s!"loop at pc {pc} iterPhi latch step must be iterPhi + 1"
              | _ => throw s!"loop at pc {pc} iterPhi latch value must be Add"
            | none => throw s!"loop at pc {pc} iterPhi missing latch"
        | _, _ => throw s!"loop at pc {pc} iterPhi out of bounds or not Phi"
        let savedAL := if isLoop then envGet env (12, 0) else none
        let mut loopEnv := env
        if let some alp := aLPhi then
          match ir.blocks[header]?, ir.insts[alp]? with
          | some hbb, some { payload := .phi alInc, .. } =>
            if !hbb.insts.contains alp then
              throw s!"loop at pc {pc} aLPhi not in header"
            let expInitAL := readConstIntScalarSym decls countRegIdx 1
            match alInc.find? fun e => e.1 == preheader with
            | some (_, pv) =>
              if !lowerSymEquiv expInitAL (symOfIrAt ir condInstBegin false sd pv 0) then
                throw s!"loop at pc {pc} aLPhi preheader init mismatch"
            | none => throw s!"loop at pc {pc} aLPhi missing preheader"
            if let some lb := latch then
              let expStepAL := readConstIntScalarSym decls countRegIdx 2
              match alInc.find? fun e => e.1 == lb with
              | some (_, lv) =>
                match ir.insts[lv]? with
                | some { payload := .binaryOp .add a b, .. } =>
                  if a != alp || !lowerSymEquiv expStepAL (symOfIrAt ir condInstBegin false sd b 0) then
                    throw s!"loop at pc {pc} aLPhi latch step mismatch"
                | _ => throw s!"loop at pc {pc} aLPhi latch value must be Add"
              | none => throw s!"loop at pc {pc} aLPhi missing latch"
          | _, _ => throw s!"loop at pc {pc} aLPhi out of bounds or not Phi"
          loopEnv := envSet loopEnv (12, 0) alp
        loopEnv := applyRegMap loopEnv dirtyPhis
        let bodyOut ← checkLowerNodes strict prog decls ir fuel loopEnv none body
        if let some lb := latch then
          if ir.blocks[lb]?.map (·.term) != some (.br header) then
            throw s!"loop at pc {pc} latch block {lb} terminator must br to header {header}"
          if !bodyOut.terminated && bodyOut.lastBlock.isSome && bodyOut.lastBlock != some lb then
            throw s!"loop at pc {pc} body exit block mismatch with latch {lb}"
        for (rk, ri, pid) in dirtyPhis do
          if rk == 15 && ri == 0xff00 then continue
          let laneCnt := if rk == 12 then 1 else 4
          let expEdges :=
            (preheader, fun l => prevAnchorOrDefault prog decls ir env (rk, ri) l) ::
            (match latch with
             | some lb => [(lb, fun l => prevAnchorOrDefault prog decls ir bodyOut.env (rk, ri) l)]
             | none => [])
          checkPhiIncomingMatch prog decls ir header pid expEdges laneCnt
        let exitEdges := (header, loopEnv) :: bodyOut.breakEdges
        checkMergeEdgesAgainstPhis prog decls ir exitBlk exitEdges exitMap
        let after := applyRegMap env exitMap
        let restored := if isLoop then
          match savedAL with | some v => envSet after (12, 0) v | none => envErase after (12, 0)
        else after
        pure { env := restored, terminated := false, lastBlock := some exitBlk,
               breakEdges := [], retEdges := bodyOut.retEdges,
               coveredPcs := pc :: bodyOut.coveredPcs,
               allowedSideEffects := bodyOut.allowedSideEffects }
    if out.terminated then
      let deadPcs := match rest with
        | [.deadSkip b e] => List.range (e - b) |>.map (b + ·)
        | _ => []
      match rest with
      | [] | [.deadSkip _ _] =>
        pure { out with coveredPcs := deadPcs ++ out.coveredPcs }
      | _ =>
        pure out
    else
      let tail ← checkLowerNodes strict prog decls ir fuel out.env out.lastBlock rest
      pure { tail with
             breakEdges := out.breakEdges ++ tail.breakEdges,
             retEdges := out.retEdges ++ tail.retEdges,
             coveredPcs := out.coveredPcs ++ tail.coveredPcs,
             allowedSideEffects := out.allowedSideEffects ++ tail.allowedSideEffects }

def validateD3dbcToIrWithReason (tr : LowerTrace) : Except String Unit := do
  let prog ← validateD3dbcDecode tr.rawWords tr.cppDecoded
  validateLowerDecls prog tr.decls tr.ir
  validateIrWellFormed tr.ir
  if let some b0 := firstBlockOfNodes tr.body then
    if b0 != 0 then throw s!"lower trace entry block {b0} must be 0"
  let initEnv : LowerEnv := { regs := [], legacyTexm := none, padCount := 0 }
  let res ← checkLowerNodes tr.strictFloat prog tr.decls tr.ir (tr.body.length + 64) initEnv none tr.body
  let mut seAllowed : Array Bool := Array.replicate tr.ir.insts.size false
  for id in res.allowedSideEffects do
    if id < seAllowed.size then seAllowed := seAllowed.set! id true
  for idx in List.range tr.ir.insts.size do
    if let some inst := tr.ir.insts[idx]? then
      if !inst.dead then
        match inst.payload with
        | .discard _ | .storeScratch _ _ _ _ | .storeOutput _ _ =>
          if !(seAllowed.getD idx false) then
            throw s!"uncovered live side-effect instruction {idx} in lowered IR"
        | _ => pure ()
  let mut pcCovered : Array Bool := Array.replicate prog.insts.size false
  for pc in res.coveredPcs do
    if pc < pcCovered.size then pcCovered := pcCovered.set! pc true
  for pc in List.range prog.insts.size do
    if let some inst := prog.insts[pc]? then
      if !isNonStepD3dbcOpcode inst.opcode && !(pcCovered.getD pc false) then
        throw s!"uncovered D3DBC instruction pc={pc} opcode={inst.opcode}"
  pure ()

def validateD3dbcToIr (tr : LowerTrace) : Bool :=
  match validateD3dbcToIrWithReason tr with
  | .ok () => true
  | .error _ => false

-- ============================================================================
-- Kernel-Proved Soundness Theorems (`F-SHADER-5.2`–`5.3`)
-- ============================================================================

theorem validateD3dbcToIr_ok_iff (tr : LowerTrace) :
    validateD3dbcToIr tr = true ↔ validateD3dbcToIrWithReason tr = .ok () := by
  unfold validateD3dbcToIr
  cases validateD3dbcToIrWithReason tr <;> simp

private theorem except_bind_ok_inv {α β : Type} {x : Except String α} {f : α → Except String β}
    {v : β} (h : (x >>= f) = .ok v) : ∃ a, x = .ok a ∧ f a = .ok v := by
  cases x with
  | error e => simp [bind, Except.bind] at h
  | ok a => exact ⟨a, rfl, h⟩

theorem validateD3dbcToIr_decode_exact (tr : LowerTrace) (h : validateD3dbcToIr tr = true) :
    ∃ dec, decodeD3dbcWords tr.rawWords = .ok dec ∧
           inlineD3dbcSubroutines dec = .ok tr.cppDecoded := by
  have hOk := (validateD3dbcToIr_ok_iff tr).mp h
  unfold validateD3dbcToIrWithReason at hOk
  have ⟨prog, hDec, _⟩ := except_bind_ok_inv hOk
  unfold validateD3dbcDecode at hDec
  have ⟨dec, hRaw, hDec⟩ := except_bind_ok_inv hDec
  have ⟨inlined, hInl, hEq⟩ := except_bind_ok_inv hDec
  split at hEq
  · cases hEq
  · rename_i hNe
    have : inlined = tr.cppDecoded := Decidable.not_not.mp hNe
    exact ⟨dec, hRaw, this ▸ hInl⟩

theorem validateD3dbcToIr_decls_sound (tr : LowerTrace) (h : validateD3dbcToIr tr = true) :
    validateLowerDecls tr.cppDecoded tr.decls tr.ir = .ok () := by
  have hOk := (validateD3dbcToIr_ok_iff tr).mp h
  unfold validateD3dbcToIrWithReason at hOk
  have ⟨prog, hDec, hRest⟩ := except_bind_ok_inv hOk
  unfold validateD3dbcDecode at hDec
  have ⟨_, _, hDec⟩ := except_bind_ok_inv hDec
  have ⟨inlined, _, hEq⟩ := except_bind_ok_inv hDec
  have hProgEq : prog = tr.cppDecoded := by
    split at hEq
    · cases hEq
    · rename_i hNe
      simp only [Except.ok.injEq] at hEq
      have : inlined = tr.cppDecoded := Decidable.not_not.mp hNe
      exact hEq.symm.trans this
  have ⟨(), hDecls, _⟩ := except_bind_ok_inv hRest
  exact hProgEq ▸ hDecls

theorem validateD3dbcToIr_step_lane_sound (O : ExtOracle) (env : RuntimeEnv)
    (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal) (exp act : SymS)
    (hEquiv : lowerSymEquiv exp act = true) :
    evalSymS O .strict env irE scAt exp = evalSymS O .strict env irE scAt act := by
  have hNorm : normLowerSymS exp = normLowerSymS act := by
    simpa [lowerSymEquiv] using hEquiv
  rw [← evalSymS_normLowerSymS O .strict env irE scAt exp,
      ← evalSymS_normLowerSymS O .strict env irE scAt act,
      hNorm]

theorem validateD3dbcToIr_checks_hold (tr : LowerTrace) (h : validateD3dbcToIr tr = true) :
    (∃ dec, decodeD3dbcWords tr.rawWords = .ok dec ∧
            inlineD3dbcSubroutines dec = .ok tr.cppDecoded) ∧
    validateLowerDecls tr.cppDecoded tr.decls tr.ir = .ok () ∧
    validateD3dbcToIrWithReason tr = .ok () :=
  ⟨validateD3dbcToIr_decode_exact tr h,
   validateD3dbcToIr_decls_sound tr h,
   (validateD3dbcToIr_ok_iff tr).mp h⟩

theorem validateD3dbcToIr_ir_deterministic (O : ExtOracle) (mm : MathMode)
    (ir : IrModule) (env : RuntimeEnv) (fuel : Nat) (o1 o2 : FinalObs)
    (h1 : evalIr O mm ir env fuel = .done o1)
    (h2 : evalIr O mm ir env fuel = .done o2) : o1 = o2 :=
  evalIr_deterministic O mm ir env fuel o1 o2 h1 h2

theorem validateD3dbcToIr_d3dbc_deterministic (O : ExtOracle) (strictFloat : Bool)
    (prog : DecodedD3dbc) (st : D3dbcState) (pc fuel : Nat) (o1 o2 : FinalObs)
    (h1 : evalD3dbc O strictFloat prog st pc fuel = .done o1)
    (h2 : evalD3dbc O strictFloat prog st pc fuel = .done o2) : o1 = o2 :=
  evalD3dbc_deterministic O strictFloat prog st pc fuel o1 o2 h1 h2

end Dxmt9D3dbcValidator
