import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.AirLang
import Dxmt9AirValidator.Narrowing
import Dxmt9AirValidator.ExpandDiscard
import Dxmt9AirValidator.SymAst
import Dxmt9AirValidator.SymExec
import Dxmt9AirValidator.SymExecSound

/-!
# Certified AIR Validator — Core Executable Checker (`F-SHADER-3.1`–`3.4`)

Defines `TranslationWitness`, structural/well-formedness checks, closed IR seed
construction, conservative cross-block `vlk` lower-bound computation, per-block
symbolic equivalence checking, and top-level `validateIrToAir` entry points.
-/

namespace Dxmt9AirValidator

/-- Untrusted witness emitted by the C++ AIR emitter before bitstream encoding.
    Every field is independently verified by `validateExpIrToAir`. -/
structure TranslationWitness where
  irToEmitBb : Array (Option Nat)
  valMap : Array (Option Nat)
  narrowMask : Array Nat
  scratchAllocaIds : Array (Option Nat)
  rawStreamBaseIds : Array (Option Nat)
  fetch4OfsIds : Array (Option Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

-- ============================================================================
-- Discard-Shift State Helpers (prevent eta-expansion timeouts in proofs)
-- ============================================================================

def shiftIrDisc (d0 : Bool) (st : IrExecState) : IrExecState :=
  { st with discarded := d0 || st.discarded }

def shiftAirDisc (d0 : Bool) (st : AirExecState) : AirExecState :=
  { st with discarded := d0 || st.discarded }

def shiftAirResDisc (d0 : Bool) : AirTermResult → AirTermResult
  | .cont r => .cont (shiftAirDisc d0 r)
  | .jumped r tgt => .jumped (shiftAirDisc d0 r) tgt
  | .returned r agg => .returned (shiftAirDisc d0 r) agg

-- ============================================================================
-- Symbolic Packing & Closedness
-- ============================================================================

def packLanesSym (m : Nat) (v : SymV) : SymV :=
  ((List.range 4).filter (fun c => maskBitNat m c)).filterMap (fun c => v[c]?)

def symSClosed : SymS → Bool
  | .leaf (.var _ _) => false
  | .leaf _ => true
  | .un _ a => symSClosed a
  | .bin _ a b => symSClosed a && symSClosed b
  | .tri _ a b c => symSClosed a && symSClosed b && symSClosed c
  | .dot2 a0 a1 b0 b1 => symSClosed a0 && symSClosed a1 && symSClosed b0 && symSClosed b1
  | .dot3 a0 a1 a2 b0 b1 b2 =>
    symSClosed a0 && symSClosed a1 && symSClosed a2 &&
    symSClosed b0 && symSClosed b1 && symSClosed b2
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3 =>
    symSClosed a0 && symSClosed a1 && symSClosed a2 && symSClosed a3 &&
    symSClosed b0 && symSClosed b1 && symSClosed b2 && symSClosed b3
  | .constFloat idx _ => symSClosed idx
  | .rawStreamLoad _ off _ => symSClosed off
  | .scratchLoad _ _ _ _ => false
  | .sample _ c0 c1 c2 c3 _ bias _ sRef _ d0 d1 d2 d3 d4 d5 _ =>
    symSClosed c0 && symSClosed c1 && symSClosed c2 && symSClosed c3 &&
    symSClosed bias && symSClosed sRef &&
    symSClosed d0 && symSClosed d1 && symSClosed d2 &&
    symSClosed d3 && symSClosed d4 && symSClosed d5

-- ============================================================================
-- Structural Checks: `Phi` Split, Lanes, Availability, Freshness, Masks
-- ============================================================================

def irLanes (m : IrModule) (id : Nat) : Nat :=
  ((m.insts[id]?.map (·.ty)).map ValueType.lanes).getD 0

def airParamEnd (air : AirModule) : Nat :=
  air.numGlobals + air.numFunctions + air.constants.size + air.params.size

def effectiveMask (m : IrModule) (w : TranslationWitness) (id : Nat) : Nat :=
  let lanes := irLanes m id
  if lanes < 4 then (1 <<< lanes) - 1
  else w.narrowMask.getD id 0xf

def isLivePhiIr (m : IrModule) (instIdx : Nat) : Bool :=
  match m.insts[instIdx]? with
  | some inst =>
    if inst.dead then false
    else match inst.payload with | .phi _ => true | _ => false
  | none => false

def isAirPhi (inst : AirInst) : Bool :=
  match inst.op with | .phi _ => true | _ => false

def splitIrPhis (m : IrModule) : List Nat → List Nat × List Nat
  | [] => ([], [])
  | x :: xs =>
    match m.insts[x]? with
    | some inst =>
      if inst.dead then splitIrPhis m xs
      else match inst.payload with
        | .phi _ =>
          let (ps, rest) := splitIrPhis m xs
          (x :: ps, rest)
        | _ => ([], x :: xs)
    | none => splitIrPhis m xs

def splitAirPhis : List AirInst → List AirInst × List AirInst
  | [] => ([], [])
  | x :: xs =>
    match x.op with
    | .phi _ =>
      let (ps, rest) := splitAirPhis xs
      (x :: ps, rest)
    | _ => ([], x :: xs)

def irInstReads : IrPayload → List Nat
  | .constFloat _ | .constFloat4 _ _ _ _ | .constInt _ | .constUInt _ | .constBool _
  | .loadInput _ | .loadConstInt _ | .loadConstBool _ | .loadRuntimeUniform _ _ _
  | .loadFunctionConstant _ | .loadVertexStream _ _ _ _ _ | .discard none | .phi _ => []
  | .loadConstFloat _ none => []
  | .loadConstFloat _ (some r) => [r]
  | .loadScratch _ idx => [idx]
  | .storeScratch _ idx val _ => [idx, val]
  | .unaryOp _ src => [src]
  | .binaryOp _ lhs rhs => [lhs, rhs]
  | .ternaryOp _ a b c => [a, b, c]
  | .swizzle src _ _ _ _ _ => [src]
  | .extractLane src _ => [src]
  | .constructVec e0 e1 e2 e3 cnt => [e0, e1, e2, e3].take cnt
  | .writeMaskMerge b v _ => [b, v]
  | .sampleTex _ _ coord bias ddx ddy _ _ _ bumpDelta =>
    coord :: ([bias, ddx, ddy, bumpDelta].filterMap id)
  | .discard (some c) => [c]
  | .storeOutput _ v => [v]

def irTermReads : IrTerm → List Nat
  | .ret | .br _ => []
  | .condBr c _ _ => [c]

def irTermSuccs : IrTerm → List Nat
  | .ret => []
  | .br t => [t]
  | .condBr _ t e => [t, e]

def runtimeUniformFieldLanes : RuntimeUniformField → Nat
  | .rawFloat4 | .ffpPsTextureFactor | .ffpPsStageConstant
  | .ffpPsBumpEnvMat | .progVsClipPlanes | .ffpPsFogColor
  | .ffpPsBumpEnvLum => 4
  | .progVsHalfPixelFixup => 2
  | _ => 1

def checkIrInstLaneWf (m : IrModule) (inst : IrInst) : Bool :=
  let l := inst.ty.lanes
  match inst.payload with
  | .constFloat _ | .constInt _ | .constUInt _ | .constBool _
  | .loadConstBool _ | .loadFunctionConstant _ | .extractLane _ _ => l == 1
  | .constFloat4 _ _ _ _ | .loadConstFloat _ _ | .loadConstInt _
  | .loadScratch _ _ | .writeMaskMerge _ _ _ | .sampleTex _ _ _ _ _ _ _ _ _ _
  | .loadVertexStream _ _ _ _ _ => l == 4
  | .loadInput iid =>
    match m.inputs[iid]? with
    | none => l == 4
    | some info =>
      if m.isRawBufferPull then l == 4
      else if !m.isVs then
        if info.kindTag == 6 || info.kindTag == 7 || info.kindTag == 8 ||
           info.kindTag == 1 || info.kindTag == 2 then l == 4
        else l == info.ty.lanes
      else
        match info.d3dType with
        | some 5 | some 7 | some 16 => info.ty.lanes == 4 && l == 4
        | some 6 | some 13 | some 14 | some 15 => l == 4
        | _ => l == info.ty.lanes
  | .unaryOp _ src => l == irLanes m src
  | .binaryOp .dp2 _ _ | .binaryOp .dp3 _ _ | .binaryOp .dp4 _ _ => l == 1
  | .binaryOp .crs _ _ => l == 4
  | .binaryOp _ lhs rhs => l == irLanes m lhs && l == irLanes m rhs
  | .ternaryOp .dp2Add _ _ _ => l == 1
  | .ternaryOp .select a b c =>
    if irLanes m a == 1 then l == irLanes m b && l == irLanes m c
    else l == irLanes m a && l == irLanes m b && l == irLanes m c
  | .ternaryOp _ a b c => l == irLanes m a && l == irLanes m b && l == irLanes m c
  | .swizzle _ _ _ _ _ outLanes => l == outLanes && outLanes ≤ 4
  | .constructVec _ _ _ _ count => l == count && count ≤ 4
  | .loadRuntimeUniform _ field _ => l == runtimeUniformFieldLanes field
  | .phi incoming => incoming.all fun e => irLanes m e.2 == l
  | .storeScratch _ _ valId mask => mask != 0xf || irLanes m valId == 4
  | .discard _ | .storeOutput _ _ => true

def checkIrLaneWf (m : IrModule) : Bool :=
  (List.range m.insts.size).all fun i =>
    match m.insts[i]? with
    | some inst =>
      if inst.dead then true
      else inst.ty.lanes ≤ 4 && checkIrInstLaneWf m inst
    | none => true

def checkNoNonRetStoreOutput (m : IrModule) : Bool :=
  m.blocks.toList.all fun bb =>
    match bb.term with
    | .ret => true
    | _ =>
      bb.insts.all fun idx =>
        match m.insts[idx]? with
        | some inst =>
          if inst.dead then true
          else match inst.payload with | .storeOutput _ _ => false | _ => true
        | none => true

def checkNoCondDiscard (m : IrModule) : Bool :=
  m.insts.toList.all fun inst =>
    if inst.dead then true
    else match inst.payload with | .discard (some _) => false | _ => true

def checkNoPreAbiSampleFields (m : IrModule) : Bool :=
  m.insts.toList.all fun inst =>
    if inst.dead then true
    else match inst.payload with
      | .sampleTex _ _ _ _ _ _ _ _ allowPs1Proj bumpDelta =>
        !allowPs1Proj && bumpDelta.isNone
      | _ => true

def checkIrBlockBodiesNoPhi (m : IrModule) : Bool :=
  m.blocks.toList.all fun bb =>
    let (_, body) := splitIrPhis m bb.insts
    body.all fun idx => !isLivePhiIr m idx

def checkEntryNoPhi (m : IrModule) : Bool :=
  match m.blocks[0]? with
  | none => false
  | some bb => bb.insts.all fun idx => !isLivePhiIr m idx

def checkAirBlockBodiesNoPhi (air : AirModule) : Bool :=
  air.blocks.toList.all fun insts =>
    let (_, body) := splitAirPhis insts
    body.all fun inst => !isAirPhi inst

def checkNoBackedgeToZero (m : IrModule) : Bool :=
  m.blocks.toList.all fun bb => (irTermSuccs bb.term).all fun t => t != 0

def checkNoAirBackedgeToZero (air : AirModule) : Bool :=
  air.blocks.toList.all fun insts =>
    insts.all fun inst =>
      match inst.op with
      | .br t => t != 0
      | .condBr _ t e => t != 0 && e != 0
      | _ => true

def checkAirParamsWf (m : IrModule) (air : AirModule) : Bool :=
  air.params.toList.all fun role =>
    match role with
    | .input iid kt _ dt =>
      match m.inputs[iid]? with
      | some info => airInputRoleScalar air.isVs kt dt == irInputInfoScalar m.isVs info
      | none => false
    | _ => true

def checkPhisDisjointIr (m : IrModule) (phis : List Nat) : Bool :=
  let defs := phis.filterMap fun idx =>
    match m.insts[idx]? with
    | some inst => if inst.dead then none else some inst.result
    | none => none
  defs.Nodup &&
  phis.all fun idx =>
    match m.insts[idx]? with
    | some inst =>
      if inst.dead then true
      else match inst.payload with
        | .phi inc => inc.all fun e => e.2 == inst.result || !defs.contains e.2
        | _ => true
    | none => true

def checkPhisDisjointAir (phis : List AirInst) : Bool :=
  let defs := phis.filterMap (·.result)
  defs.Nodup &&
  phis.all fun inst =>
    match inst.op with
    | .phi inc => inc.all fun e => inst.result == some e.1 || !defs.contains e.1
    | _ => true

def defsOfList (m : IrModule) (xs : List Nat) : List Nat :=
  xs.filterMap fun idx =>
    match m.insts[idx]? with
    | some inst =>
      if inst.dead then none
      else match inst.payload with
        | .storeScratch _ _ _ _ | .discard _ | .storeOutput _ _ => none
        | _ => some inst.result
    | none => none

def listInterNat (a b : List Nat) : List Nat := a.filter fun x => b.contains x

def dedupAdd (acc : List Nat) (xs : List Nat) : List Nat :=
  xs.foldl (fun a x => if a.contains x then a else x :: a) acc

def listSubsetNat (a b : List Nat) : Bool := a.all fun x => b.contains x

/-- Collects incoming IR value IDs required by live `Phi`s in `dstBb` on edge `srcBb -> dstBb`. -/
def phiIncomingFrom (m : IrModule) (dstBb srcBb : Nat) : List Nat :=
  match m.blocks[dstBb]? with
  | none => []
  | some bb =>
    bb.insts.filterMap fun idx =>
      match m.insts[idx]? with
      | some inst =>
        if inst.dead then none
        else match inst.payload with
          | .phi inc => (inc.find? (fun e => e.1 == srcBb)).map Prod.snd
          | _ => none
      | none => none

/-- Values guaranteed available on the edge `srcBb -> dstBb`: the intersection
    `availIn[dstBb]` unioned with `Phi` incoming values sent specifically by `srcBb`. -/
def edgeLiveVals (m : IrModule) (avail : Array (List Nat)) (srcBb dstBb : Nat) : List Nat :=
  if dstBb == 0 then []
  else dedupAdd (avail.getD dstBb []) (phiIncomingFrom m dstBb srcBb)

def computeAvailInAux (m : IrModule) (w : TranslationWitness) (rounds : Nat)
    (avail : Array (List Nat)) : Array (List Nat) :=
  match rounds with
  | 0 => avail
  | k + 1 =>
    let allReach := (List.range m.blocks.size).filter fun b => (w.irToEmitBb[b]?.join).isSome
    let next := (List.range m.blocks.size).foldl (fun arr b =>
      if b == 0 then arr.setIfInBounds 0 []
      else if !(w.irToEmitBb[b]?.join).isSome then arr
      else
        let preds := allReach.filter fun p =>
          match m.blocks[p]? with
          | some pbb => (irTermSuccs pbb.term).contains b
          | none => false
        match preds with
        | [] => arr.setIfInBounds b []
        | p0 :: ps =>
          let outOf := fun p =>
            match m.blocks[p]? with
            | some pbb => dedupAdd (arr.getD p []) (defsOfList m pbb.insts)
            | none => []
          let inter := ps.foldl (fun acc p => listInterNat acc (outOf p)) (outOf p0)
          arr.setIfInBounds b inter) avail
    computeAvailInAux m w k next

def computeAvailIn (m : IrModule) (w : TranslationWitness) : Array (List Nat) :=
  let allDefs := (List.range m.insts.size).filter fun i =>
    match m.insts[i]? with | some inst => !inst.dead | none => false
  let init := (Array.replicate m.blocks.size allDefs).setIfInBounds 0 []
  computeAvailInAux m w (m.blocks.size + 2) init

def checkBodyReadsAvail (m : IrModule) (body : List Nat) (avail0 : List Nat) : Bool :=
  match body with
  | [] => true
  | idx :: rest =>
    match m.insts[idx]? with
    | none => checkBodyReadsAvail m rest avail0
    | some inst =>
      if inst.dead then checkBodyReadsAvail m rest avail0
      else
        (irInstReads inst.payload).all (fun r => avail0.contains r) &&
        let avail1 := match inst.payload with
          | .storeScratch _ _ _ _ | .discard _ | .storeOutput _ _ => avail0
          | _ => if avail0.contains inst.result then avail0 else inst.result :: avail0
        checkBodyReadsAvail m rest avail1

def checkAvailAtBlock (m : IrModule) (w : TranslationWitness)
    (avail : Array (List Nat)) (b : Nat) : Bool :=
  match m.blocks[b]? with
  | none => false
  | some bb =>
    let aIn := avail.getD b []
    let (phis, body) := splitIrPhis m bb.insts
    let phiDefs := defsOfList m phis
    let aAfterPhi := dedupAdd aIn phiDefs
    let aOut := dedupAdd aAfterPhi (defsOfList m body)
    phiDefs.all (fun r => !aIn.contains r) &&
    checkBodyReadsAvail m body aAfterPhi &&
    (irTermReads bb.term).all (fun r => aOut.contains r) &&
    (irTermSuccs bb.term).all (fun tgt =>
      (w.irToEmitBb[tgt]?.join).isSome &&
      listSubsetNat (edgeLiveVals m avail b tgt) aOut) &&
    (phis.all fun idx =>
      match m.insts[idx]? with
      | some inst =>
        if inst.dead then true
        else match inst.payload with
          | .phi inc =>
            (List.range m.blocks.size).all fun p =>
              if !(w.irToEmitBb[p]?.join).isSome then true
              else match m.blocks[p]? with
                | some pbb =>
                  if !(irTermSuccs pbb.term).contains b then true
                  else match inc.find? (fun e => e.1 == p) with
                    | some (_, v) =>
                      (dedupAdd (avail.getD p []) (defsOfList m pbb.insts)).contains v &&
                      (phiIncomingFrom m b p).contains v
                    | none => false
                | none => true
          | _ => true
      | none => true)

def checkAvailInvariant (m : IrModule) (w : TranslationWitness)
    (avail : Array (List Nat)) : Bool :=
  (avail.getD 0 []).isEmpty &&
  (List.range m.blocks.size).all fun b =>
    if (w.irToEmitBb[b]?.join).isSome then checkAvailAtBlock m w avail b else true

def auxIdList (w : TranslationWitness) : List Nat :=
  (w.scratchAllocaIds.toList.filterMap id) ++
  (w.rawStreamBaseIds.toList.filterMap id) ++
  (w.fetch4OfsIds.toList.filterMap id)

/-- `valMap[irId]` may refer to constants/params `< airParamEnd air`; only
    auxiliary entry-block IDs must be strictly `≥ airParamEnd air`, pairwise
    distinct, and disjoint from `valMap`. -/
def checkAuxDisjoint (air : AirModule) (w : TranslationWitness) : Bool :=
  let pEnd := airParamEnd air
  let aux := auxIdList w
  aux.Nodup &&
  aux.all (fun aid => aid ≥ pEnd) &&
  w.valMap.toList.all fun opt =>
    match opt with
    | none => true
    | some v => !aux.contains v

def checkAirIdsFresh (air : AirModule) (w : TranslationWitness) : Bool :=
  let pEnd := airParamEnd air
  let aux := auxIdList w
  (List.range air.blocks.size).all fun eb =>
    match air.blocks[eb]? with
    | none => true
    | some insts =>
      insts.all fun inst =>
        match inst.result with
        | none => true
        | some rid => rid ≥ pEnd && (if eb == 0 then true else !aux.contains rid)

/-- Only live-in values mapped to AIR instruction IDs `≥ airParamEnd air` need
    explicit clobber checking; `< airParamEnd air` are protected by `checkAirIdsFresh`. -/
def checkAirNoClobber (air : AirModule) (w : TranslationWitness)
    (availIn : List Nat) (insts : List AirInst) : Bool :=
  let pEnd := airParamEnd air
  let liveAirIds := availIn.filterMap fun id =>
    match w.valMap[id]?.join with
    | some aid => if aid ≥ pEnd then some aid else none
    | none => none
  insts.all fun inst =>
    match inst.result with
    | none => true
    | some rid => !liveAirIds.contains rid

def checkMaskWf (m : IrModule) (w : TranslationWitness) : Bool :=
  (List.range m.insts.size).all fun id =>
    match m.insts[id]? with
    | some inst =>
      if inst.dead then true
      else match w.valMap[id]?.join with
        | none => true
        | some _ =>
          let mk := effectiveMask m w id
          if inst.ty.lanes < 4 then mk == (1 <<< inst.ty.lanes) - 1
          else mk > 0 && mk < 16
    | none => true

-- ============================================================================
-- Closed IR Seeds (Supporting `valMap[irId] < airParamEnd air`)
-- ============================================================================

def mkVarSym (lanes id : Nat) : SymV :=
  (List.range lanes).map fun c => .leaf (.var id c)

def pureConstSymForIr (m : IrModule) (id : Nat) : Option SymV :=
  match m.insts[id]? with
  | none => none
  | some inst =>
    match inst.payload with
    | .constFloat b =>
      if inst.ty.scalar == .float16 then some [sF16 (f32BitsToF16Bits b)] else some [sF32 b]
    | .constFloat4 x y z w =>
      if inst.ty.scalar == .float16 then
        some [sF16 (f32BitsToF16Bits x), sF16 (f32BitsToF16Bits y),
              sF16 (f32BitsToF16Bits z), sF16 (f32BitsToF16Bits w)]
      else some [sF32 x, sF32 y, sF32 z, sF32 w]
    | .constInt w => some [sI32 w]
    | .constUInt w => some [sI32 w]
    | .constBool b => some [sBool b]
    | .loadConstFloat idx none =>
      if !m.hasRuntimeConstWrites then
        match lookupDefFloat m.defFloats idx with
        | some [SVal.vF32 x, SVal.vF32 y, SVal.vF32 z, SVal.vF32 w] =>
          some [sF32 x, sF32 y, sF32 z, sF32 w]
        | _ => none
      else none
    | .loadInput iid =>
      if m.isRawBufferPull || m.isVs then none
      else match m.inputs[iid]? with
        | some info =>
          match info.kindTag with
          | 6 => some [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32]
          | 7 => some [sF32 bitsOneF32, sF32 bitsOneF32, sF32 bitsOneF32, sF32 bitsOneF32]
          | 8 => some [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsOneF32]
          | _ => none
        | none => none
    | _ => none

def seedSymForIr? (m : IrModule) (air : AirModule) (w : TranslationWitness)
    (id : Nat) : Option SymV :=
  match m.insts[id]? with
  | none => none
  | some inst =>
    match inst.payload with
    | .phi _ => none
    | _ =>
      match pureConstSymForIr m id with
      | some cSym => some cSym
      | none =>
        match w.valMap[id]?.join with
        | some airId =>
          if airId < airParamEnd air && effectiveMask m w id == (1 <<< inst.ty.lanes) - 1 then
            match symAirLookup? (initAirSeedSymVals air) airId with
            | some (.vec cSym) =>
              if cSym.length == inst.ty.lanes && cSym.all symSClosed then some cSym
              else none
            | _ => none
          else none
        | none => none

def isClosedIrSeed (m : IrModule) (air : AirModule) (w : TranslationWitness) (id : Nat) : Bool :=
  (seedSymForIr? m air w id).isSome

def seedSymForIr (m : IrModule) (air : AirModule) (w : TranslationWitness) (id : Nat) : SymV :=
  match seedSymForIr? m air w id with
  | some cSym => cSym
  | none => mkVarSym (irLanes m id) id

def maskActiveLanes (mk : Nat) : List Nat :=
  (List.range 4).filter (fun c => maskBitNat mk c)

def findPosNatAux : List Nat → Nat → Nat → Option Nat
  | [], _, _ => none
  | y :: ys, x, idx => if y == x then some idx else findPosNatAux ys x (idx + 1)

def findPosNat (xs : List Nat) (x : Nat) : Option Nat :=
  findPosNatAux xs x 0

def seedSymInBlock (m : IrModule) (air : AirModule) (w : TranslationWitness)
    (ids : List Nat) (id : Nat) : SymV :=
  match seedSymForIr? m air w id with
  | some cSym => cSym
  | none =>
    let lanes := irLanes m id
    let pEnd := airParamEnd air
    match w.valMap[id]?.join with
    | some airId =>
      if airId ≥ pEnd then
        match ids.find? (fun r => w.valMap[r]?.join == some airId) with
        | some rep =>
          if rep == id then mkVarSym lanes id
          else
            let mkId := effectiveMask m w id
            let mkRep := effectiveMask m w rep
            let activeId := maskActiveLanes mkId
            let repPacked := packLanesSym mkRep (seedSymForIr m air w rep)
            if activeId.length == repPacked.length &&
               activeId.all (fun c => decide (c < lanes)) then
              (List.range lanes).map fun c =>
                match findPosNat activeId c with
                | some pos => repPacked.getD pos (.leaf (.var id c))
                | none => .leaf (.var id c)
            else mkVarSym lanes id
        | none => mkVarSym lanes id
      else
        match symAirLookup? (initAirSeedSymVals air) airId with
        | some (.vec cSym) =>
          let mkId := effectiveMask m w id
          let activeId := maskActiveLanes mkId
          if cSym.all symSClosed && activeId.length == cSym.length &&
             activeId.all (fun c => decide (c < lanes)) then
            (List.range lanes).map fun c =>
              match findPosNat activeId c with
              | some pos => cSym.getD pos (.leaf (.var id c))
              | none => .leaf (.var id c)
          else mkVarSym lanes id
        | _ => mkVarSym lanes id
    | none => mkVarSym lanes id

def buildIrSeed (m : IrModule) (air : AirModule) (w : TranslationWitness)
    (ids : List Nat) : List (Nat × SymV) :=
  ids.map fun id => (id, seedSymInBlock m air w ids id)

def mkFetch4OfsSym (mm : MathMode) (sd : IrSamplerInfo) : SymV :=
  let fm := (mm == .fastMath)
  let wFlt := SymS.un .uiToFp (.leaf (.texWidth sd.index sd.isDepth))
  let hFlt := SymS.un .uiToFp (.leaf (.texHeight sd.index sd.isDepth))
  [SymS.bin (.fbin .div fm) (sF32 bitsFetch4OfsF32) wFlt,
   SymS.bin (.fbin .div fm) (sF32 bitsFetch4OfsF32) hFlt]

def buildAuxAirSeeds (mm : MathMode) (m : IrModule) (w : TranslationWitness)
    (isEntry : Bool) : List (Nat × SymVal) :=
  if isEntry then []
  else
    let allocs := (List.range w.scratchAllocaIds.size).filterMap fun sid =>
      (w.scratchAllocaIds[sid]?.join).map fun aid => (aid, SymVal.ptr (.scratch sid (sI32 0)))
    let bases := (List.range w.rawStreamBaseIds.size).filterMap fun s =>
      (w.rawStreamBaseIds[s]?.join).map fun rid => (rid, SymVal.vec [symRawStreamBase mm m.toCfg s])
    let f4s := (List.range w.fetch4OfsIds.size).filterMap fun s =>
      match w.fetch4OfsIds[s]?.join, m.samplers[s]? with
      | some fid, some sd => some (fid, SymVal.vec (mkFetch4OfsSym mm sd))
      | _, _ => none
    allocs ++ bases ++ f4s

/-- Seeds `initAirSeedSymVals air`, non-entry aux pointers/offsets, and only
    live-in `valMap` entries with `airId ≥ airParamEnd air` (values below
    `airParamEnd air` are already present in `initAirSeedSymVals air`). -/
def buildAirSeed (mm : MathMode) (m : IrModule) (air : AirModule)
    (w : TranslationWitness) (isEntry : Bool) (liveIrIds : List Nat) : List (Nat × SymVal) :=
  let pEnd := airParamEnd air
  let irPairs := liveIrIds.filterMap fun id =>
    match w.valMap[id]?.join with
    | some airId =>
      if airId ≥ pEnd then
        let mk := effectiveMask m w id
        some (airId, SymVal.vec (packLanesSym mk (seedSymForIr m air w id)))
      else none
    | none => none
  initAirSeedSymVals air ++ buildAuxAirSeeds mm m w isEntry ++ irPairs

-- ============================================================================
-- Conservative Cross-Block Lower-Bound (`vlk`) Computation & Check
-- ============================================================================

def vlkAt (arr : Array (Array Nat)) (id lane : Nat) : Nat :=
  let v := (arr.getD id #[]).getD lane 0
  mkVlk (vlkLb v) (vlkUbLe1 v) (vlkAbsGe1e3 v)

def isConstOneAt (m : IrModule) (id lane : Nat) : Bool :=
  match m.insts[id]? with
  | none => false
  | some inst =>
    if inst.dead || inst.ty.scalar != .float32 then false
    else match inst.payload with
      | .constFloat b => b == bitsOneF32
      | .constFloat4 x y z w => [x, y, z, w].getD lane 0 == bitsOneF32
      | _ => false

def computeVlkStep (m : IrModule) (cur : Array (Array Nat)) : Array (Array Nat) :=
  (List.range m.insts.size).foldl (fun acc id =>
    let fn := vlkAt acc
    match m.insts[id]? with
    | none => acc
    | some inst =>
      if inst.dead || inst.ty.scalar != .float32 then acc
      else
        let row : Array Nat := (List.range inst.ty.lanes).toArray.map fun lane =>
          match inst.payload with
          | .constFloat b =>
            mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0) (f32BitsLe1 b)
              (f32BitsAbsGe1e3 b)
          | .constFloat4 x y z w =>
            let b := [x, y, z, w].getD lane 0
            mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0) (f32BitsLe1 b)
              (f32BitsAbsGe1e3 b)
          | .loadConstFloat idx none =>
            if !m.hasRuntimeConstWrites then
              match lookupDefFloat m.defFloats idx with
              | some dv =>
                match dv.getD lane .vUndef with
                | .vF32 b =>
                  mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0)
                    (f32BitsLe1 b) (f32BitsAbsGe1e3 b)
                | _ => 0
              | none => 0
            else 0
          | .unaryOp .neg src => mkVlk 0 false (vlkAbsGe1e3 (fn src lane))
          | .unaryOp .saturate _ | .unaryOp .frc _ => mkVlk 1 true
          | .unaryOp .abs src => mkVlk 1 false (vlkAbsGe1e3 (fn src lane))
          | .unaryOp .exp2 _ | .unaryOp .exp _ => mkVlk 1 false
          | .unaryOp .sqrt src => mkVlk (if vlkLb (fn src lane) ≥ 1 then 1 else 0) false
          | .unaryOp .rsq src | .unaryOp .rcp src => mkVlk (if vlkLb (fn src lane) == 2 then 1 else 0) false
          | .binaryOp .slt _ _ | .binaryOp .sge _ _ => mkVlk 1 true
          | .binaryOp .dp2 l r =>
            if l == r then
              mkVlk (if vlkAbsGe1e3 (fn l 0) || vlkAbsGe1e3 (fn l 1) then 2 else 1) false
            else 0
          | .binaryOp .dp3 l r =>
            if l == r then
              mkVlk (if vlkAbsGe1e3 (fn l 0) || vlkAbsGe1e3 (fn l 1) || vlkAbsGe1e3 (fn l 2)
                     then 2 else 1) false
            else 0
          | .binaryOp .dp4 l r =>
            if l == r then
              mkVlk (if vlkAbsGe1e3 (fn l 0) || vlkAbsGe1e3 (fn l 1) || vlkAbsGe1e3 (fn l 2) ||
                        vlkAbsGe1e3 (fn l 3)
                     then 2 else 1) false
            else 0
          | .binaryOp .mul l r =>
            let ia := fn l lane; let ib := fn r lane
            let lb := if l == r || (vlkLb ia ≥ 1 && vlkLb ib ≥ 1) then 1 else 0
            let ub := vlkLb ia ≥ 1 && vlkUbLe1 ia && vlkLb ib ≥ 1 && vlkUbLe1 ib
            mkVlk lb ub
          | .binaryOp .add l r =>
            let la := vlkLb (fn l lane); let lb := vlkLb (fn r lane)
            if (la == 2 && lb ≥ 1) || (la ≥ 1 && lb == 2) then mkVlk 2 false
            else if la ≥ 1 && lb ≥ 1 then mkVlk 1 false
            else 0
          | .binaryOp .sub l r =>
            if isConstOneAt m l lane then
              let ir := fn r lane
              mkVlk (if vlkUbLe1 ir then 1 else 0) (vlkLb ir ≥ 1)
            else 0
          | .binaryOp .max l r =>
            let ia := fn l lane; let ib := fn r lane
            mkVlk (max (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia && vlkUbLe1 ib)
          | .binaryOp .min l r =>
            let ia := fn l lane; let ib := fn r lane
            mkVlk (min (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia || vlkUbLe1 ib)
          | .ternaryOp .mad a b c =>
            let lc := vlkLb (fn c lane)
            let pos := a == b || (vlkLb (fn a lane) ≥ 1 && vlkLb (fn b lane) ≥ 1)
            if lc == 2 then (if pos then mkVlk 2 false else 0)
            else if lc ≥ 1 then (if pos then mkVlk 1 false else 0)
            else 0
          | .ternaryOp .lrp t b c =>
            let it := fn t lane
            if vlkLb it ≥ 1 && vlkUbLe1 it then
              let j := vlkJoin (fn b lane) (fn c lane)
              mkVlk (vlkLb j) (vlkUbLe1 j)
            else 0
          | .ternaryOp .select _ t f | .ternaryOp .cmp _ t f | .ternaryOp .cnd _ t f =>
            vlkJoin (fn t lane) (fn f lane)
          | .swizzle src l0 l1 l2 l3 _ =>
            let sl := [l0, l1, l2, l3].getD lane 0
            if irLanes m src == 1 then fn src 0 else fn src sl
          | .extractLane src sl => fn src sl
          | .constructVec e0 e1 e2 e3 _ => fn ([e0, e1, e2, e3].getD lane 0) 0
          | .writeMaskMerge b v mask =>
            if (mask &&& (1 <<< lane)) != 0 then fn v lane else fn b lane
          | .phi inc =>
            match inc with
            | [] => 0
            | e0 :: es => es.foldl (fun a e => vlkJoin a (fn e.2 lane)) (fn e0.2 lane)
          | _ => 0
        acc.setIfInBounds id row) cur

def computeVlkAux (m : IrModule) : Nat → Array (Array Nat) → Array (Array Nat)
  | 0, cur => cur
  | k + 1, cur => computeVlkAux m k (computeVlkStep m cur)

def computeVlkTable (m : IrModule) : Array (Array Nat) :=
  computeVlkAux m 4 (Array.replicate m.insts.size #[])

def computeVlk (m : IrModule) : Nat → Nat → Nat :=
  vlkAt (computeVlkTable m)

-- ============================================================================
-- Per-Block Checks (`checkBlockPhis`, `checkEntryAux`, `checkBlockEquiv`)
-- ============================================================================

def checkBlockPhis (m : IrModule) (w : TranslationWitness)
    (b : Nat) (irPhis : List Nat) (airPhis : List AirInst) : Bool :=
  checkPhisDisjointIr m irPhis &&
  checkPhisDisjointAir airPhis &&
  irPhis.all fun idx =>
    match m.insts[idx]? with
    | some inst =>
      if inst.dead then true
      else match inst.payload with
        | .phi irInc =>
          match w.valMap[inst.result]?.join with
          | none => true
          | some airRes =>
            let phiMk := effectiveMask m w inst.result
            (phiMk != 0) &&
            match airPhis.find? (fun ai => ai.result == some airRes) with
            | none => false
            | some ai =>
              match ai.op with
              | .phi airInc =>
                (List.range m.blocks.size).all fun p =>
                  match w.irToEmitBb[p]?.join with
                  | none => true
                  | some pEmit =>
                    match m.blocks[p]? with
                    | none => true
                    | some pbb =>
                      if !(irTermSuccs pbb.term).contains b then true
                      else match irInc.find? (fun e => e.1 == p), airInc.find? (fun e => e.2 == pEmit) with
                        | some (_, irV), some (airV, _) =>
                          w.valMap[irV]?.join == some airV &&
                          effectiveMask m w irV == phiMk &&
                          irLanes m irV == inst.ty.lanes
                        | _, _ => false
              | _ => false
        | _ => false
    | none => false

def checkEntryAux (mm : MathMode) (m : IrModule) (w : TranslationWitness)
    (airVals : List (Nat × SymVal)) : Bool :=
  (List.range w.scratchAllocaIds.size).all (fun sid =>
    match w.scratchAllocaIds[sid]?.join with
    | none => true
    | some aid => decide (symAirLookup? airVals aid = some (.ptr (.scratch sid (sI32 0))))) &&
  (List.range w.rawStreamBaseIds.size).all (fun s =>
    match w.rawStreamBaseIds[s]?.join with
    | none => true
    | some rid => decide (symAirLookup? airVals rid = some (.vec [symRawStreamBase mm m.toCfg s]))) &&
  (List.range w.fetch4OfsIds.size).all (fun s =>
    match w.fetch4OfsIds[s]?.join, m.samplers[s]? with
    | none, _ => true
    | some _, none => false
    | some fid, some sd => decide (symAirLookup? airVals fid = some (.vec (mkFetch4OfsSym mm sd))))

def checkLiveOutVal (m : IrModule) (air : AirModule) (w : TranslationWitness)
    (irVals : List (Nat × SymV)) (airVals : List (Nat × SymVal)) (id : Nat) : Bool :=
  match symIrLookup irVals id with
  | none => false
  | some irV =>
    (if isClosedIrSeed m air w id then decide (irV = seedSymForIr m air w id) else true) &&
    match w.valMap[id]?.join with
    | none => true
    | some airId =>
      match symAirLookup? airVals airId with
      | some (.vec airV) => decide (airV = packLanesSym (effectiveMask m w id) irV)
      | _ => false

def checkExpectedRet (m : IrModule) (irOuts : List (Nat × SymV)) (fields : List SymV) : Bool :=
  fields.length == m.outFieldCount &&
  (List.range m.outFieldCount).all fun f =>
    let expected :=
      if m.extraFsColorField == some f then
        [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32]
      else if m.extraVsPosField == some f then
        [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsOneF32]
      else
        ((irOuts.find? (fun e => e.1 == f)).map Prod.snd).getD []
    decide (fields.getD f [] = expected)

def checkVlkAtBlock (m : IrModule) (vlk : Nat → Nat → Nat)
    (irPhis : List Nat) (irVals : List (Nat × SymV)) : Bool :=
  irPhis.all (fun idx =>
    match m.insts[idx]? with
    | some inst =>
      if inst.dead then true
      else match inst.payload with
        | .phi inc =>
          (List.range inst.ty.lanes).all fun lane =>
            let req := vlk inst.result lane
            inc.all fun e => vlkCovers (vlk e.2 lane) req
        | _ => true
    | none => true) &&
  irVals.all fun (id, sv) =>
    (List.range (irLanes m id)).all fun lane =>
      vlkCovers (certInterval vlk (sv.getD lane sUndef)) (vlk id lane)

def checkBlockEquivWithReason (mm : MathMode) (m : IrModule) (air : AirModule)
    (w : TranslationWitness) (avail : Array (List Nat)) (vlk : Nat → Nat → Nat)
    (b : Nat) : Except String Unit :=
  match w.irToEmitBb[b]?.join with
  | none => .ok ()
  | some emitBb =>
    match m.blocks[b]?, air.blocks[emitBb]? with
    | none, _ => .error s!"missing ir block {b}"
    | _, none => .error s!"missing air block {emitBb} for ir block {b}"
    | some bb, some airInsts =>
      let isEntry := (b == 0)
      if isEntry && emitBb != 0 then .error s!"entry block 0 must map to emitBb 0, got {emitBb}"
      else if !isEntry && emitBb == 0 then .error s!"non-entry block {b} maps to emitBb 0"
      else
        let (irPhis, irBody) := splitIrPhis m bb.insts
        let (airPhis, airBody) := splitAirPhis airInsts
        let aIn := avail.getD b []
        let aAfterPhi := dedupAdd aIn (defsOfList m irPhis)
        let inTy := airInScalarOf air.isVs air.params
        let varTy := fun (id : Nat) => (m.insts[id]?.map (·.ty)).map ValueType.scalar
        if !checkBlockPhis m w b irPhis airPhis then
          .error s!"phi mismatch at ir block {b} / emit block {emitBb}"
        else if !checkAirNoClobber air w aIn airInsts then
          .error s!"air clobbers live-in value at ir block {b}"
        else
          let irSeed := buildIrSeed m air w aAfterPhi
          let airSeed := buildAirSeed mm m air w isEntry aAfterPhi
          let symIr := symExecIrBlock mm m irSeed irBody
          let symAir := symExecAirBlock mm m.isVs isEntry m.maxConstIdx vlk inTy varTy airSeed airBody
          if !symIr.ok then
            .error s!"symbolic ir execution failed at ir block {b}"
          else if !symAir.ok then
            .error s!"symbolic air execution failed at emit block {emitBb} (ir block {b})"
          else if !checkVlkAtBlock m vlk irPhis symIr.vals then
            .error s!"vlk lower-bound check failed at ir block {b}"
          else if symIr.discarded != symAir.discarded then
            .error s!"discard state mismatch at ir block {b}"
          else if !decide (symIr.scratchLog = symAir.scratchLog) then
            .error s!"scratch log mismatch at ir block {b}"
          else if isEntry && !checkEntryAux mm m w symAir.vals then
            .error s!"entry aux pointer/offset check failed at block 0"
          else
            match bb.term, symAir.term with
            | .ret, .ret fields =>
              if checkExpectedRet m symIr.outputs fields then .ok ()
              else .error s!"return aggregate mismatch at ir block {b}"
            | .br tgt, .br tgtEmit =>
              if tgt == 0 || tgtEmit == 0 || w.irToEmitBb[tgt]?.join != some tgtEmit then
                .error s!"branch target mismatch at ir block {b}"
              else if (edgeLiveVals m avail b tgt).all (checkLiveOutVal m air w symIr.vals symAir.vals) then
                .ok ()
              else .error s!"live-out mismatch across branch from ir block {b} to {tgt}"
            | .condBr cId tBb eBb, .condBr condS tEmit eEmit =>
              if tBb == 0 || eBb == 0 || tEmit == 0 || eEmit == 0 ||
                 w.irToEmitBb[tBb]?.join != some tEmit || w.irToEmitBb[eBb]?.join != some eEmit then
                .error s!"condBr target mismatch at ir block {b}"
              else if !decide (symIrLookup symIr.vals cId = some [condS]) then
                .error s!"condBr condition mismatch at ir block {b}"
              else if (edgeLiveVals m avail b tBb).all (checkLiveOutVal m air w symIr.vals symAir.vals) &&
                      (edgeLiveVals m avail b eBb).all (checkLiveOutVal m air w symIr.vals symAir.vals) then
                .ok ()
              else .error s!"live-out mismatch across condBr from ir block {b} to ({tBb},{eBb})"
            | _, _ => .error s!"terminator mismatch at ir block {b}"

def checkBlockEquiv (mm : MathMode) (m : IrModule) (air : AirModule)
    (w : TranslationWitness) (avail : Array (List Nat)) (vlk : Nat → Nat → Nat)
    (b : Nat) : Bool :=
  match checkBlockEquivWithReason mm m air w avail vlk b with
  | .ok () => true
  | .error _ => false

-- ============================================================================
-- Top-Level Validation Entry Points
-- ============================================================================

def validateExpIrToAirLoop (mm : MathMode) (expIr : IrModule) (air : AirModule)
    (w : TranslationWitness) (avail : Array (List Nat)) (vlk : Nat → Nat → Nat)
    (b : Nat) : Except String Unit :=
  if b ≥ expIr.blocks.size then .ok ()
  else match checkBlockEquivWithReason mm expIr air w avail vlk b with
    | .ok () => validateExpIrToAirLoop mm expIr air w avail vlk (b + 1)
    | .error e => .error e
termination_by expIr.blocks.size - b

def validateExpIrToAirWithReason (mm : MathMode) (expIr : IrModule) (air : AirModule)
    (w : TranslationWitness) : Except String Unit :=
  if expIr.blocks.size == 0 then .error "empty ir module"
  else if expIr.isVs != air.isVs then .error "shader stage mismatch"
  else if expIr.outFieldCount != air.outFieldCount then .error "output field count mismatch"
  else if w.irToEmitBb[0]?.join != some 0 then .error "entry block 0 not mapped to emitBb 0"
  else if !checkIrTypeWf expIr then .error "ir type well-formedness failed"
  else if !checkIrLaneWf expIr then .error "ir lane well-formedness failed"
  else if !checkNoNonRetStoreOutput expIr then .error "non-ret block contains storeOutput"
  else if !checkNoCondDiscard expIr then .error "expanded ir still contains conditional discard"
  else if !checkNoPreAbiSampleFields expIr then .error "expanded ir still contains pre-ABI SampleTex fields"
  else if !checkIrBlockBodiesNoPhi expIr then .error "ir block body contains phi"
  else if !checkEntryNoPhi expIr then .error "entry block 0 contains phi"
  else if !checkAirBlockBodiesNoPhi air then .error "air block body contains phi"
  else if !checkNoBackedgeToZero expIr then .error "ir has backedge to entry block 0"
  else if !checkNoAirBackedgeToZero air then .error "air has backedge to entry block 0"
  else if !checkAirParamsWf expIr air then .error "air parameter role mismatch"
  else if !checkAuxDisjoint air w then .error "aux or valMap id collision"
  else if !checkAirIdsFresh air w then .error "air result id collides with globals/consts/params/aux"
  else if !checkMaskWf expIr w then .error "invalid narrowMask in witness"
  else
    let avail := computeAvailIn expIr w
    let vlkTable := computeVlkTable expIr
    if !checkAvailInvariant expIr w avail then .error "ssa availability invariant failed"
    else validateExpIrToAirLoop mm expIr air w avail (vlkAt vlkTable) 0

def validateExpIrToAir (mm : MathMode) (expIr : IrModule) (air : AirModule)
    (w : TranslationWitness) : Bool :=
  match validateExpIrToAirWithReason mm expIr air w with
  | .ok () => true
  | .error _ => false

def validateIrToAirWithReason (mm : MathMode) (preIr expIr : IrModule) (air : AirModule)
    (w : TranslationWitness) : Except String Unit :=
  if !checkWfAllExpand preIr then .error "pre-ir failed wfForExpand"
  else if !checkNoPreAbiSampleFields preIr then .error "pre-ir still contains pre-ABI SampleTex fields"
  else if !checkExpandDiscards preIr expIr then .error "expandConditionalDiscards mismatch"
  else validateExpIrToAirWithReason mm expIr air w

def validateIrToAir (mm : MathMode) (preIr expIr : IrModule) (air : AirModule)
    (w : TranslationWitness) : Bool :=
  match validateIrToAirWithReason mm preIr expIr air w with
  | .ok () => true
  | .error _ => false

theorem validateIrToAir_ok_iff (mm : MathMode) (preIr expIr : IrModule) (air : AirModule)
    (w : TranslationWitness) :
    validateIrToAir mm preIr expIr air w = true ↔
      validateIrToAirWithReason mm preIr expIr air w = .ok () := by
  unfold validateIrToAir
  cases validateIrToAirWithReason mm preIr expIr air w <;> simp

end Dxmt9AirValidator
