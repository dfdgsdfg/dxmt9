import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.SymExecSound
import Dxmt9MslValidator.OptValidator
import Dxmt9Semantics.PpNarrowPolicySemantics

/-!
# Certified `_pp` Selective FP16 Narrowing Validator (`PP_TRACE_V1`)

Independently certifies `preIr -> postIr` produced by `narrowPartialPrecisionFp16`:
1. `strict` mode rejects any narrowing and requires `preIr == postIr`.
2. Both `preIr` and `postIr` pass `checkIrTypeWf`, share identical declarations,
   CFG block count, block IDs, and terminators (`condBr` condition mapped up to
   a boundary cast).
3. Transitive backward hazard closure (`computePpHazardMask`) protects every
   texture coordinate/LOD/grad/bump delta, `oDepth` (`semTag == 3`), `discard`
   condition, `condBr` condition, scratch index/value, relative constant-buffer
   address, `floatToInt` input, and all transitive inputs to non-FP16-safe
   SFU/div/pow/int-float ops. Forward unbounded-magnitude closure protects all
   transitive consumers of `rcp`/`rsq`/`exp2`/`exp`/`div`/`pow` until a
   range-clamping barrier (`saturate`/`slt`/`sge`).
4. Every narrowed instruction is live, `float32`, hazard-free, and either
   bears `ppHints[i] = true` (for allowlisted ALU/lane/phi/half-sample ops) or
   is an exact IEEE-754 FP16 constant (`isExactF16F32Bits`).
5. Every live `postIr` instruction either corresponds 1-to-1 (preserving CFG
   block order and payload shape up to boundary casts) to a live `preIr`
   instruction with `scalar = if narrowedPre[p] then float16 else pre.scalar`,
   or is a pure boundary cast (`castF32ToF16` / `castF16ToF32`) over a mapped
   pre-IR value.
-/

namespace Dxmt9MslValidator

open Dxmt9AirValidator
open Dxmt9Semantics.PpNarrowPolicy

private def unaryKindOrd : UnaryKind → Nat
  | .neg => 0 | .abs => 1 | .rcp => 2 | .rsq => 3 | .sqrt => 4 | .exp2 => 5
  | .log2 => 6 | .frc => 7 | .sin => 8 | .cos => 9 | .exp => 10 | .floor => 11
  | .round => 12 | .saturate => 13 | .sgn => 14 | .ddx => 15 | .ddy => 16
  | .castF32ToF16 => 17 | .castF16ToF32 => 18 | .floatToInt => 19 | .intToFloat => 20
  | .not => 21

private def binaryKindOrd : BinaryKind → Nat
  | .add => 0 | .sub => 1 | .mul => 2 | .div => 3 | .min => 4 | .max => 5
  | .pow => 6 | .slt => 7 | .sge => 8 | .eq => 9 | .ne => 10 | .gt => 11
  | .ge => 12 | .lt => 13 | .le => 14 | .dp2 => 15 | .dp3 => 16 | .dp4 => 17
  | .crs => 18 | .and => 19 | .or => 20 | .bitAnd => 21 | .shr => 22

private def ternaryKindOrd : TernaryKind → Nat
  | .mad => 0 | .lrp => 1 | .cmp => 2 | .cnd => 3 | .dp2Add => 4 | .select => 5

/-- Untrusted witness emitted by `narrowPartialPrecisionFp16` (`PP_TRACE_V1`). -/
structure PpWitness where
  ppHints : Array Bool
  narrowedPre : Array Bool
  postToPreVal : Array (Option Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

/-- Direct operand IDs of an `IrPayload` (used for transitive hazard propagation). -/
def irPayloadOperands : IrPayload → List Nat
  | .constFloat _ | .constFloat4 _ _ _ _ | .constInt _ | .constUInt _ | .constBool _
  | .loadInput _ | .loadConstFloat _ none | .loadConstInt _ | .loadConstBool _
  | .loadRuntimeUniform _ _ _ | .loadFunctionConstant _ | .loadVertexStream _ _ _ _ _
  | .discard none => []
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
  | .sampleTex _ _ coord bias ddx ddy _ _ _ bd =>
    coord :: ([bias, ddx, ddy, bd].filterMap id)
  | .discard (some c) => [c]
  | .storeOutput _ v => [v]
  | .phi incoming => incoming.map Prod.snd

private def markIds (mask : Array Bool) (ids : List Nat) : Array Bool :=
  ids.foldl (fun acc id => if id < acc.size then acc.setIfInBounds id true else acc) mask

private def isPrecisionHazardUnary (op : UnaryKind) : Bool :=
  ppIsPrecisionHazardUnaryOrd (unaryKindOrd op)

private def isPrecisionHazardBinary (op : BinaryKind) : Bool :=
  ppIsPrecisionHazardBinaryOrd (binaryKindOrd op)

private def isUnboundedProducer : IrPayload → Bool
  | .unaryOp op _ => ppIsUnboundedUnaryOrd (unaryKindOrd op)
  | .binaryOp op _ _ => ppIsUnboundedBinaryOrd (binaryKindOrd op)
  | _ => false

private def isRangeClampBarrier : IrPayload → Bool
  | .unaryOp op _ => ppIsRangeClampUnaryOrd (unaryKindOrd op)
  | .binaryOp op _ _ => ppIsRangeClampBinaryOrd (binaryKindOrd op)
  | _ => false

private def markLaneIds (mask : Array Nat) (pairs : List (Nat × Nat)) : Array Nat :=
  pairs.foldl (fun acc (id, lm) =>
    let m4 := lm &&& 0xf
    if id < acc.size && m4 != 0 then
      acc.setIfInBounds id ((acc.getD id 0) ||| m4)
    else acc) mask

private def ppBackPropOperands (p : IrPayload) (m : Nat) : List (Nat × Nat) :=
  let m4 := m &&& 0xf
  if m4 == 0 then []
  else match p with
    | .extractLane src lane =>
      let lm := ppExtractLaneBackpropMask m4 lane
      if lm != 0 then [(src, lm)] else []
    | .constructVec e0 e1 e2 e3 cnt =>
      let elems := [e0, e1, e2, e3]
      (List.range (min 4 cnt)).filterMap fun k =>
        if (m4 &&& (1 <<< k)) != 0 then some (elems.getD k 0, 1) else none
    | .writeMaskMerge base val wm =>
      let baseMask := ppWriteMaskMergeBackpropBase m4 wm
      let valMask := ppWriteMaskMergeBackpropVal m4 wm
      (if baseMask != 0 then [(base, baseMask)] else []) ++
      (if valMask != 0 then [(val, valMask)] else [])
    | .swizzle src x y z w outLanes =>
      let srcMask := ppSwizzleBackpropMask m4 x y z w outLanes
      if srcMask != 0 then [(src, srcMask)] else []
    | .unaryOp op src =>
      [(src, ppUnaryBackpropMask (unaryKindOrd op) m4)]
    | .binaryOp op lhs rhs =>
      let lm := ppBinaryBackpropMask (binaryKindOrd op) m4
      [(lhs, lm), (rhs, lm)]
    | .ternaryOp op a b c =>
      let ms := ppTernaryBackpropMasks (ternaryKindOrd op) m4
      [(a, ms.aMask), (b, ms.bMask), (c, ms.cMask)]
    | .phi incoming => incoming.map fun (_, v) => (v, m4)
    | _ => (irPayloadOperands p).map fun op => (op, 0xf)

private def ppSeedHazards (preIr : IrModule) : Array Nat :=
  let n := preIr.insts.size
  let m0 := Array.replicate n 0
  let markAll (acc : Array Nat) (ids : List Nat) : Array Nat :=
    markLaneIds acc (ids.map fun id => (id, 0xf))
  let m1 := preIr.insts.foldl (fun acc inst =>
    if inst.dead then acc
    else match inst.payload with
      | .sampleTex _ _ coord bias ddx ddy _ _ _ bd =>
        markAll acc (coord :: [bias, ddx, ddy, bd].filterMap id)
      | .storeOutput oid vid =>
        if preIr.outputs[oid]?.map (·.semTag) == some 3 then markAll acc [vid] else acc
      | .discard (some c) => markAll acc [c]
      | .loadScratch _ idx => markAll acc [idx]
      | .storeScratch _ idx val _ => markAll acc [idx, val]
      | .loadConstFloat _ (some rel) => markAll acc [rel]
      | .unaryOp op src =>
        if isPrecisionHazardUnary op then markAll acc [src] else acc
      | .binaryOp op lhs rhs =>
        if isPrecisionHazardBinary op then markAll acc [lhs, rhs] else acc
      | _ => acc) m0
  preIr.blocks.foldl (fun acc bb =>
    match bb.term with
    | .condBr c _ _ => markAll acc [c]
    | _ => acc) m1

private def ppPropagateHazardsOnce (preIr : IrModule) (mask : Array Nat) : Array Nat :=
  (List.range preIr.insts.size).foldl (fun acc i =>
    let m := acc.getD i 0
    if m != 0 then
      match preIr.insts[i]? with
      | some inst => if inst.dead then acc else markLaneIds acc (ppBackPropOperands inst.payload m)
      | none => acc
    else acc) mask

private def ppPropagateHazards (preIr : IrModule) : Nat → Array Nat → Array Nat
  | 0, mask => mask
  | fuel + 1, mask =>
    let next := ppPropagateHazardsOnce preIr mask
    if next == mask then mask else ppPropagateHazards preIr fuel next

private def ppSeedUnbounded (preIr : IrModule) : Array Bool :=
  (List.range preIr.insts.size).foldl (fun acc i =>
    match preIr.insts[i]? with
    | some inst => if !inst.dead && isUnboundedProducer inst.payload then markIds acc [i] else acc
    | none => acc) (Array.replicate preIr.insts.size false)

private def ppPropagateUnboundedOnce (preIr : IrModule) (mask : Array Bool) : Array Bool :=
  (List.range preIr.insts.size).foldl (fun acc i =>
    if acc.getD i false then acc
    else match preIr.insts[i]? with
      | some inst =>
        if !inst.dead && !isRangeClampBarrier inst.payload &&
           (irPayloadOperands inst.payload).foldl (fun r op => r || acc.getD op false) false then
          markIds acc [i]
        else acc
      | none => acc) mask

private def ppPropagateUnbounded (preIr : IrModule) : Nat → Array Bool → Array Bool
  | 0, mask => mask
  | fuel + 1, mask =>
    let next := ppPropagateUnboundedOnce preIr mask
    if next == mask then mask else ppPropagateUnbounded preIr fuel next

/-- Deterministic hazard mask: lane-aware transitive backward closure from
    exact-precision and SFU/div/pow/int-float roots unioned with forward
    unbounded-magnitude closure from `rcp`/`rsq`/`exp2`/`exp`/`div`/`pow`
    stopped at `saturate`/`slt`/`sge`. -/
def computePpHazardMask (preIr : IrModule) : Array Bool :=
  let bwd := ppPropagateHazards preIr (preIr.insts.size * 4) (ppSeedHazards preIr)
  let fwd := ppPropagateUnbounded preIr preIr.insts.size (ppSeedUnbounded preIr)
  (List.range preIr.insts.size).foldl (fun acc i =>
    if (bwd.getD i 0 != 0) || fwd.getD i false then markIds acc [i] else acc)
    (Array.replicate preIr.insts.size false)

def isFp16SafeUnary (op : UnaryKind) : Bool :=
  ppIsFp16SafeUnaryOrd (unaryKindOrd op)

def isFp16SafeBinary (op : BinaryKind) : Bool :=
  ppIsFp16SafeBinaryOrd (binaryKindOrd op)

def isFp16SafeTernary (op : TernaryKind) : Bool :=
  ppIsFp16SafeTernaryOrd (ternaryKindOrd op)

/-- Checks whether pre-IR instruction `i` is legally narrowable to `float16`. -/
def checkPreInstNarrowAllowed (preIr : IrModule) (hazard : Array Bool)
    (w : PpWitness) (i : Nat) : Bool :=
  match preIr.insts[i]? with
  | none => false
  | some inst =>
    if inst.dead || inst.ty.scalar != .float32 || hazard.getD i false then false
    else
      let hinted := w.ppHints.getD i false
      match inst.payload with
      | .constFloat b => isExactF16F32Bits b
      | .constFloat4 x y z wv =>
        isExactF16F32Bits x && isExactF16F32Bits y &&
        isExactF16F32Bits z && isExactF16F32Bits wv
      | .unaryOp op _ => hinted && isFp16SafeUnary op
      | .binaryOp op _ _ => hinted && isFp16SafeBinary op
      | .ternaryOp op _ _ _ => hinted && isFp16SafeTernary op
      | .swizzle .. | .extractLane .. | .constructVec .. | .writeMaskMerge .. | .phi _ =>
        hinted
      | .sampleTex sid kind _ _ _ _ _ _ _ _ =>
        match preIr.samplers[sid]? with
        | some sd =>
          hinted &&
          ppSampleHalfEligible sd.fusedTileSlot.isSome sd.isHalf sd.isDepth sd.isShadow
            (kind == .fetch4 && sd.texType == .twoD)
        | none => false
      | _ => false

def isPpBoundaryCast (p : IrPayload) : Option Nat :=
  match p with
  | .unaryOp .castF32ToF16 src => some src
  | .unaryOp .castF16ToF32 src => some src
  | _ => none

/-- True iff pre-IR instruction `id` is a live `castF32ToF16` whose source is
    narrowed to `float16` by `w`, making the cast redundant and elidable. -/
def isElidedPreCast (preIr : IrModule) (w : PpWitness) (id : Nat) : Bool :=
  match preIr.insts[id]? with
  | some inst =>
    if inst.dead then false
    else match inst.payload with
      | .unaryOp .castF32ToF16 src => ppCanElidePreCastF32ToF16 true (w.narrowedPre.getD src false)
      | _ => false
  | none => false

private def isExactF16ConstPayload : IrPayload → Bool
  | .constFloat b => isExactF16F32Bits b
  | .constFloat4 x y z wv =>
    isExactF16F32Bits x && isExactF16F32Bits y &&
    isExactF16F32Bits z && isExactF16F32Bits wv
  | _ => false

/-- True iff `inst` is a live `float16` literal whose bits are exact IEEE-754 FP16. -/
def isExactF16ConstInst (inst : IrInst) : Bool :=
  !inst.dead && inst.ty.scalar == .float16 && isExactF16ConstPayload inst.payload

/-- True iff `postInst` is a zero-cost exact FP16 literal clone of live pre-IR
    `float32` constant `preOpId`. -/
def isExactF16ConstCloneOf (preIr : IrModule) (preOpId : Nat) (postInst : IrInst) : Bool :=
  isExactF16ConstInst postInst &&
  match preIr.insts[preOpId]? with
  | some preInst =>
    !preInst.dead &&
    preInst.ty.scalar == .float32 &&
    preInst.ty.lanes == postInst.ty.lanes &&
    preInst.payload == postInst.payload
  | none => false

/-- True iff `postOpId` maps directly to `preOpId` (or to the narrowed source
    of an elided pre-IR `castF32ToF16`), is a live boundary cast whose source
    maps directly to `preOpId`, or is an exact FP16 literal clone of `preOpId`. -/
def ppOperandMapsTo (preIr : IrModule) (w : PpWitness) (postIr : IrModule)
    (preOpId postOpId : Nat) : Bool :=
  match w.postToPreVal[postOpId]? with
  | some (some p) =>
    p == preOpId ||
    (match preIr.insts[preOpId]? with
     | some inst =>
       !inst.dead &&
       (match inst.payload with
        | .unaryOp .castF32ToF16 src => ppCanElidePreCastF32ToF16 true (w.narrowedPre.getD src false) && p == src
        | _ => false)
     | none => false)
  | some none =>
    match postIr.insts[postOpId]? with
    | some inst =>
      if inst.dead then false
      else
        (match isPpBoundaryCast inst.payload with
         | some src => w.postToPreVal[src]? == some (some preOpId)
         | none => false) || isExactF16ConstCloneOf preIr preOpId inst
    | none => false
  | none => false

private def ppOptOperandMapsTo (preIr : IrModule) (w : PpWitness) (postIr : IrModule)
    (preOpt postOpt : Option Nat) : Bool :=
  match preOpt, postOpt with
  | none, none => true
  | some a, some b => ppOperandMapsTo preIr w postIr a b
  | _, _ => false

/-- Checks that `postP` has the exact same opcode and metadata as `preP`, with
    every operand mapped via `ppOperandMapsTo`. -/
def ppPayloadShapeMatches (preIr : IrModule) (w : PpWitness) (postIr : IrModule)
    (preP postP : IrPayload) : Bool :=
  let opEq := ppOperandMapsTo preIr w postIr
  let optEq := ppOptOperandMapsTo preIr w postIr
  match preP, postP with
  | .constFloat b1, .constFloat b2 => b1 == b2
  | .constFloat4 x1 y1 z1 w1, .constFloat4 x2 y2 z2 w2 =>
    x1 == x2 && y1 == y2 && z1 == z2 && w1 == w2
  | .constInt a, .constInt b => a == b
  | .constUInt a, .constUInt b => a == b
  | .constBool a, .constBool b => a == b
  | .loadInput a, .loadInput b => a == b
  | .loadConstFloat i1 r1, .loadConstFloat i2 r2 => i1 == i2 && optEq r1 r2
  | .loadConstInt a, .loadConstInt b => a == b
  | .loadConstBool a, .loadConstBool b => a == b
  | .loadScratch s1 i1, .loadScratch s2 i2 => s1 == s2 && opEq i1 i2
  | .storeScratch s1 i1 v1 m1, .storeScratch s2 i2 v2 m2 =>
    s1 == s2 && opEq i1 i2 && opEq v1 v2 && m1 == m2
  | .unaryOp op1 s1, .unaryOp op2 s2 => op1 == op2 && opEq s1 s2
  | .binaryOp op1 l1 r1, .binaryOp op2 l2 r2 => op1 == op2 && opEq l1 l2 && opEq r1 r2
  | .ternaryOp op1 a1 b1 c1, .ternaryOp op2 a2 b2 c2 =>
    op1 == op2 && opEq a1 a2 && opEq b1 b2 && opEq c1 c2
  | .swizzle s1 x1 y1 z1 w1 o1, .swizzle s2 x2 y2 z2 w2 o2 =>
    opEq s1 s2 && x1 == x2 && y1 == y2 && z1 == z2 && w1 == w2 && o1 == o2
  | .extractLane s1 l1, .extractLane s2 l2 => opEq s1 s2 && l1 == l2
  | .constructVec a1 b1 c1 d1 n1, .constructVec a2 b2 c2 d2 n2 =>
    n1 == n2 &&
    ((List.range (min 4 n1)).all fun k =>
      opEq ([a1, b1, c1, d1].getD k 0) ([a2, b2, c2, d2].getD k 0))
  | .writeMaskMerge b1 v1 m1, .writeMaskMerge b2 v2 m2 =>
    opEq b1 b2 && opEq v1 v2 && m1 == m2
  | .sampleTex s1 k1 c1 bi1 dx1 dy1 pr1 fl1 ap1 bd1,
    .sampleTex s2 k2 c2 bi2 dx2 dy2 pr2 fl2 ap2 bd2 =>
    s1 == s2 && k1 == k2 && opEq c1 c2 && optEq bi1 bi2 && optEq dx1 dx2 &&
    optEq dy1 dy2 && pr1 == pr2 && fl1 == fl2 && ap1 == ap2 && optEq bd1 bd2
  | .discard c1, .discard c2 => optEq c1 c2
  | .storeOutput o1 v1, .storeOutput o2 v2 => o1 == o2 && opEq v1 v2
  | .loadRuntimeUniform s1 f1 i1, .loadRuntimeUniform s2 f2 i2 =>
    s1 == s2 && f1 == f2 && i1 == i2
  | .loadFunctionConstant a, .loadFunctionConstant b => a == b
  | .loadVertexStream s1 o1 d1 st1 i1, .loadVertexStream s2 o2 d2 st2 i2 =>
    s1 == s2 && o1 == o2 && d1 == d2 && st1 == st2 && i1 == i2
  | .phi inc1, .phi inc2 =>
    inc1.length == inc2.length &&
    (List.zip inc1 inc2).all (fun ((b1, v1), (b2, v2)) => b1 == b2 && opEq v1 v2)
  | _, _ => false

private def liveInstIds (m : IrModule) (ids : List Nat) : List Nat :=
  ids.filter fun id =>
    match m.insts[id]? with
    | some inst => !inst.dead
    | none => false

private def nonCastPreIds (postToPre : Array (Option Nat)) (ids : List Nat) : Option (List Nat) :=
  ids.foldr (fun id acc? =>
    match acc?, postToPre[id]? with
    | some acc, some (some p) => some (p :: acc)
    | some acc, some none => some acc
    | _, _ => none) (some [])

private def checkBlockMatch (preIr postIr : IrModule) (w : PpWitness) (b : Nat) : Bool :=
  match preIr.blocks[b]?, postIr.blocks[b]? with
  | some preBb, some postBb =>
    if preBb.id != postBb.id then false
    else
      let termOk :=
        match preBb.term, postBb.term with
        | .ret, .ret => true
        | .br t1, .br t2 => t1 == t2
        | .condBr c1 t1 e1, .condBr c2 t2 e2 =>
          t1 == t2 && e1 == e2 && ppOperandMapsTo preIr w postIr c1 c2
        | _, _ => false
      if !termOk then false
      else
        let preLive := (liveInstIds preIr preBb.insts).filter fun id => !isElidedPreCast preIr w id
        let postLive := liveInstIds postIr postBb.insts
        match nonCastPreIds w.postToPreVal postLive with
        | some mapped => mapped == preLive
        | none => false
  | _, _ => false

private def checkPostInstEntry (preIr postIr : IrModule) (w : PpWitness) (j : Nat) : Bool :=
  match postIr.insts[j]? with
  | none => false
  | some postInst =>
    if postInst.dead then true
    else match w.postToPreVal[j]? with
      | some (some p) =>
        match preIr.insts[p]? with
        | some preInst =>
          !preInst.dead &&
          !isElidedPreCast preIr w p &&
          postInst.ty.lanes == preInst.ty.lanes &&
          postInst.ty.scalar == (if w.narrowedPre.getD p false then .float16 else preInst.ty.scalar) &&
          ppPayloadShapeMatches preIr w postIr preInst.payload postInst.payload
        | none => false
      | some none =>
        (match isPpBoundaryCast postInst.payload with
         | some src =>
           match w.postToPreVal[src]? with
           | some (some _) => true
           | _ => false
         | none => false) || isExactF16ConstInst postInst
      | none => false

/-- Executable validator for `PP_TRACE_V1` (`preIr -> postIr` under witness `w`). -/
def validatePpNarrowWithReason (mode : MathMode) (preIr postIr : IrModule)
    (w : PpWitness) : Except String Unit := do
  if w.ppHints.size != preIr.insts.size then
    throw "ppHints size mismatch"
  if w.narrowedPre.size != preIr.insts.size then
    throw "narrowedPre size mismatch"
  if w.postToPreVal.size != postIr.insts.size then
    throw "postToPreVal size mismatch"
  if mode == .strict then
    if w.narrowedPre.any id then
      throw "FP16 narrowing rejected in strict mode"
    if preIr != postIr then
      throw "strict mode requires unchanged IR"
  if !checkIrTypeWf preIr then
    throw "preIr failed checkIrTypeWf"
  if !checkIrTypeWf postIr then
    throw "postIr failed checkIrTypeWf"
  if !irDeclsMatch preIr postIr || preIr.major != postIr.major || preIr.minor != postIr.minor then
    throw "module declarations mismatch between preIr and postIr"
  if preIr.blocks.size != postIr.blocks.size then
    throw "block count mismatch"
  let hazard := computePpHazardMask preIr
  for i in List.range preIr.insts.size do
    if w.narrowedPre.getD i false then
      if !checkPreInstNarrowAllowed preIr hazard w i then
        throw s!"illegal narrowing at pre-IR inst {i}"
  for b in List.range preIr.blocks.size do
    if !checkBlockMatch preIr postIr w b then
      throw s!"block mismatch at bb {b}"
  for j in List.range postIr.insts.size do
    if !checkPostInstEntry preIr postIr w j then
      throw s!"post-IR inst validation failed at {j}"

def validatePpNarrow (mode : MathMode) (preIr postIr : IrModule) (w : PpWitness) : Bool :=
  match validatePpNarrowWithReason mode preIr postIr w with
  | .ok () => true
  | .error _ => false

private theorem forIn_range_ok_imp {n : Nat} {p : Nat → Bool} {msg : Nat → String} {k : Except String Unit}
    (h : (do
      forIn (List.range n) PUnit.unit fun i _ =>
        if p i then do
          throw (msg i)
          pure (ForInStep.yield PUnit.unit)
        else pure (ForInStep.yield PUnit.unit)
      k) = .ok ()) :
    (∀ i, i < n → p i = false) ∧ k = .ok () := by
  have hGen : ∀ (xs : List Nat),
      (do
        forIn xs PUnit.unit fun i _ =>
          if p i then do
            throw (msg i)
            pure (ForInStep.yield PUnit.unit)
          else pure (ForInStep.yield PUnit.unit)
        k) = .ok () →
      (∀ i ∈ xs, p i = false) ∧ k = .ok () := by
    intro xs
    induction xs with
    | nil =>
      intro hr
      simp only [List.forIn_nil, Bind.bind, Pure.pure, Except.bind, Except.pure,
                 throw, throwThe, MonadExceptOf.throw] at hr
      exact ⟨(fun _ hm => by cases hm), hr⟩
    | cons x rest ih =>
      intro hr
      simp only [List.forIn_cons, Bind.bind, Pure.pure, Except.bind, Except.pure,
                 throw, throwThe, MonadExceptOf.throw] at hr
      cases hpx : p x with
      | true => simp [hpx] at hr
      | false =>
        simp only [hpx, Bool.false_eq_true, ↓reduceIte] at hr
        have ⟨hRest, hk⟩ := ih hr
        exact ⟨fun i hm => by
          rcases List.mem_cons.mp hm with rfl | h'
          · exact hpx
          · exact hRest i h', hk⟩
  have ⟨hAll, hk⟩ := hGen (List.range n) h
  exact ⟨fun i hi => hAll i (List.mem_range.mpr hi), hk⟩

private theorem if_throw_ok_imp {c : Bool} {msg : String} {rest : Except String Unit}
    (h : (if c = true then Except.error msg else rest) = .ok ()) :
    c = false ∧ rest = .ok () := by
  cases c <;> simp at h ⊢; exact h

/-- Top-level soundness theorem for `validatePpNarrowWithReason`:
    accepted witnesses guarantee well-typed `postIr`, zero narrowing in
    `strict` mode, hazard-free allowlisted narrowing (with `ppHint` or exact
    FP16 constant), and strict 1-to-1 structural correspondence (modulo pure
    boundary casts) for every live `postIr` instruction. -/
theorem validatePpNarrow_sound (mode : MathMode) (preIr postIr : IrModule) (w : PpWitness)
    (h : validatePpNarrowWithReason mode preIr postIr w = .ok ()) :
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
      | none => False) := by
  unfold validatePpNarrowWithReason at h
  simp only [Bind.bind, Pure.pure, Except.bind, Except.pure,
             throw, throwThe, MonadExceptOf.throw] at h
  have ⟨_, h⟩ := if_throw_ok_imp h
  have ⟨hNarrowSz, h⟩ := if_throw_ok_imp h
  have ⟨_, h⟩ := if_throw_ok_imp h
  have hNarrowSzEq : w.narrowedPre.size = preIr.insts.size := by
    simpa [bne_eq_false_iff_eq] using hNarrowSz
  have hStrict : mode = .strict → (∀ (i : Nat), w.narrowedPre[i]? ≠ some true) ∧ (preIr == postIr) = true := by
    cases hm : mode with
    | fastMath => intro hc; cases hc
    | strict =>
      intro _
      rw [hm] at h
      simp only [show (MathMode.strict == MathMode.strict) = true from rfl, ↓reduceIte] at h
      have ⟨hNoAny, h⟩ := if_throw_ok_imp h
      have ⟨hEqIr, _⟩ := if_throw_ok_imp h
      refine ⟨?_, ?_⟩
      · intro i hi
        have hAnyTrue : w.narrowedPre.any id = true := Array.any_iff_exists.mpr (by
          have ⟨hk, hget⟩ := Array.getElem?_eq_some_iff.mp hi
          exact ⟨i, hk, Nat.zero_le i, hk, hget⟩)
        rw [hNoAny] at hAnyTrue; cases hAnyTrue
      · simpa [bne] using hEqIr
  have hAfterStrict : (do
      if (!checkIrTypeWf preIr) = true then throw "preIr failed checkIrTypeWf"
      if (!checkIrTypeWf postIr) = true then throw "postIr failed checkIrTypeWf"
      if (!irDeclsMatch preIr postIr || preIr.major != postIr.major || preIr.minor != postIr.minor) = true then
        throw "module declarations mismatch between preIr and postIr"
      if (preIr.blocks.size != postIr.blocks.size) = true then throw "block count mismatch"
      for i in List.range preIr.insts.size do
        if w.narrowedPre.getD i false = true then
          if (!checkPreInstNarrowAllowed preIr (computePpHazardMask preIr) w i) = true then
            throw s!"illegal narrowing at pre-IR inst {i}"
      for b in List.range preIr.blocks.size do
        if (!checkBlockMatch preIr postIr w b) = true then throw s!"block mismatch at bb {b}"
      for j in List.range postIr.insts.size do
        if (!checkPostInstEntry preIr postIr w j) = true then
          throw s!"post-IR inst validation failed at {j}" : Except String Unit) = Except.ok () := by
    cases hm : mode with
    | fastMath =>
      rw [hm] at h
      simp only [show (MathMode.fastMath == MathMode.strict) = false from rfl,
                 Bool.false_eq_true, ↓reduceIte] at h
      simpa [Bind.bind, Pure.pure, Except.bind, Except.pure,
             throw, throwThe, MonadExceptOf.throw] using h
    | strict =>
      rw [hm] at h
      simp only [show (MathMode.strict == MathMode.strict) = true from rfl, ↓reduceIte] at h
      have ⟨_, h⟩ := if_throw_ok_imp h
      have ⟨_, h⟩ := if_throw_ok_imp h
      simpa [Bind.bind, Pure.pure, Except.bind, Except.pure,
             throw, throwThe, MonadExceptOf.throw] using h
  simp only [Bind.bind, Pure.pure, Except.bind, Except.pure,
             throw, throwThe, MonadExceptOf.throw] at hAfterStrict
  have ⟨hPreWfN, hAfterStrict⟩ := if_throw_ok_imp hAfterStrict
  have ⟨hPostWfN, hAfterStrict⟩ := if_throw_ok_imp hAfterStrict
  have ⟨hDeclsN, hAfterStrict⟩ := if_throw_ok_imp hAfterStrict
  have ⟨_, hAfterStrict⟩ := if_throw_ok_imp hAfterStrict
  have hPreWf : checkIrTypeWf preIr = true := by cases hc : checkIrTypeWf preIr <;> simp_all
  have hPostWf : checkIrTypeWf postIr = true := by cases hc : checkIrTypeWf postIr <;> simp_all
  have hDecls : irDeclsMatch preIr postIr = true := by
    cases hc : irDeclsMatch preIr postIr <;> simp_all
  have hNarGen : ∀ (xs : List Nat),
      (do
        forIn xs PUnit.unit fun i _ =>
          if w.narrowedPre.getD i false = true then
            if (!checkPreInstNarrowAllowed preIr (computePpHazardMask preIr) w i) = true then
              throw s!"illegal narrowing at pre-IR inst {i}"
            else pure (ForInStep.yield PUnit.unit)
          else pure (ForInStep.yield PUnit.unit)
        (do
          for b in List.range preIr.blocks.size do
            if (!checkBlockMatch preIr postIr w b) = true then throw s!"block mismatch at bb {b}"
          for j in List.range postIr.insts.size do
            if (!checkPostInstEntry preIr postIr w j) = true then
              throw s!"post-IR inst validation failed at {j}" : Except String Unit)) = Except.ok () →
      (∀ i ∈ xs, w.narrowedPre.getD i false = true →
        checkPreInstNarrowAllowed preIr (computePpHazardMask preIr) w i = true) ∧
      (∀ j, j < postIr.insts.size → checkPostInstEntry preIr postIr w j = true) := by
    intro xs
    induction xs with
    | nil =>
      intro hr
      simp only [List.forIn_nil, Bind.bind, Pure.pure, Except.bind, Except.pure,
                 throw, throwThe, MonadExceptOf.throw] at hr
      have ⟨_, hPostLoop⟩ := forIn_range_ok_imp (n := preIr.blocks.size)
        (p := fun b => !checkBlockMatch preIr postIr w b) hr
      have ⟨hPostAll, _⟩ := forIn_range_ok_imp (n := postIr.insts.size)
        (p := fun j => !checkPostInstEntry preIr postIr w j) hPostLoop
      exact ⟨(fun _ hm => by cases hm), fun j hj => by
        have hpj := hPostAll j hj; cases hc : checkPostInstEntry preIr postIr w j <;> simp_all⟩
    | cons x rest ih =>
      intro hr
      simp only [List.forIn_cons, Bind.bind, Pure.pure, Except.bind, Except.pure,
                 throw, throwThe, MonadExceptOf.throw] at hr
      cases hx : w.narrowedPre.getD x false with
      | false =>
        simp only [hx, Bool.false_eq_true, ↓reduceIte] at hr
        have ⟨hR, hP⟩ := ih hr
        exact ⟨fun i hm hi => by
          rcases List.mem_cons.mp hm with rfl | h'
          · rw [hx] at hi; cases hi
          · exact hR i h' hi, hP⟩
      | true =>
        simp only [hx, ↓reduceIte] at hr
        cases ha : checkPreInstNarrowAllowed preIr (computePpHazardMask preIr) w x with
        | false => simp [ha] at hr
        | true =>
          simp only [ha, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hr
          have ⟨hR, hP⟩ := ih hr
          exact ⟨fun i hm hi => by
            rcases List.mem_cons.mp hm with rfl | h'
            · exact ha
            · exact hR i h' hi, hP⟩
  have ⟨hNarrowOk, hPostOk⟩ := hNarGen (List.range preIr.insts.size) hAfterStrict
  refine ⟨hPreWf, hPostWf, hDecls, hStrict, ?_, ?_⟩
  · intro i hi
    have hlt : i < preIr.insts.size := by
      rw [← hNarrowSzEq]
      exact (Array.getElem?_eq_some_iff.mp hi).1
    have hGet : w.narrowedPre.getD i false = true := by
      rw [Array.getD_eq_getD_getElem?, hi]; rfl
    have hAllow := hNarrowOk i (List.mem_range.mpr hlt) hGet
    refine ⟨?_, hAllow⟩
    unfold checkPreInstNarrowAllowed at hAllow
    cases hp : preIr.insts[i]? with
    | none => simp [hp] at hAllow
    | some pInst =>
      simp only [hp] at hAllow
      cases hh : (computePpHazardMask preIr).getD i false with
      | false => rfl
      | true => simp [hh] at hAllow
  · intro j inst hj hLive
    have hlt : j < postIr.insts.size := (Array.getElem?_eq_some_iff.mp hj).1
    have hEntry := hPostOk j hlt
    unfold checkPostInstEntry at hEntry
    simp only [hj, hLive, Bool.false_eq_true, ↓reduceIte] at hEntry
    cases hm : w.postToPreVal[j]? with
    | none => simp [hm] at hEntry
    | some optP =>
      simp only [hm] at hEntry
      cases optP with
      | none =>
        simp only [Bool.or_eq_true] at hEntry
        rcases hEntry with hCast | hConst
        · cases hc : isPpBoundaryCast inst.payload with
          | none => simp [hc] at hCast
          | some src =>
            simp only [hc] at hCast
            cases hs : w.postToPreVal[src]? with
            | none => simp [hs] at hCast
            | some optS =>
              cases optS with
              | none => simp [hs] at hCast
              | some p => exact Or.inl ⟨src, rfl, p, hs⟩
        · exact Or.inr hConst
      | some p =>
        cases hp : preIr.insts[p]? with
        | none => simp [hp] at hEntry
        | some preInst =>
          simp only [hp, Bool.and_eq_true, Bool.not_eq_true', beq_iff_eq] at hEntry
          rcases hEntry with ⟨⟨⟨⟨hPreLive, hNotElided⟩, hLanes⟩, hSc⟩, hShape⟩
          have scalar_eq_of_beq : ∀ {a b : ScalarType}, (a == b) = true → a = b := by
            intro a b he; cases a <;> cases b <;> first | rfl | cases he
          exact ⟨preInst, hp, hPreLive, hNotElided, hLanes, scalar_eq_of_beq hSc, hShape⟩

end Dxmt9MslValidator
