import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.SymAst
import Dxmt9AirValidator.SymExec
import Dxmt9AirValidator.ValidatorCore
import Dxmt9MslValidator.OptOracle
import Dxmt9MslValidator.SplitCondBlock

/-!
# Certified Shared SSA Optimizer Validator (`F-SHADER-4.2`)

Validates `preIr -> postIr` produced by `optimizeSsaIr` (`OPT_TRACE_V1`):
- Pass 1 constant folding
- Pass 2A non-negative-guarded `Pow` strength reduction
- Pass 2B `Sin`/`Cos` range reduction and `Cmp` offset folding
- Pass 2 dominator CSE & algebraic identities
- Pass 3 dead-branch folding & single-predecessor `Phi` elimination
- Pass 3.5 `Mul+Add/Sub -> Mad`
- Pass 3.75 backward demanded-lane pruning (`demandedPost`)
- Pass 4 DCE + compaction (`postToPreVal`, `postToPreBlock`)
-/

namespace Dxmt9MslValidator

open Dxmt9AirValidator

/-- Untrusted witness emitted by `optimizeSsaIrWithTrace`. Every field is
    independently checked by `validateIrOptWithReason`. -/
structure OptWitness where
  postToPreBlock : Array Nat
  postToPreVal : Array (Option Nat)
  demandedPost : Array Nat
  domPre : Array (List Nat)
  preSplitIr : Option IrModule := none
  demandedPreSplit : Option (Array Nat) := none
  splitSteps : List (Nat × Nat × Nat) := []
  deriving DecidableEq, Repr, BEq, Inhabited

def irDeclsMatch (pre post : IrModule) : Bool :=
  pre.isVs == post.isVs &&
  pre.inputs == post.inputs &&
  pre.outputs == post.outputs &&
  pre.samplers == post.samplers &&
  pre.scratchCounts == post.scratchCounts &&
  pre.defFloats == post.defFloats &&
  pre.outFieldCount == post.outFieldCount &&
  pre.extraVsPosField == post.extraVsPosField &&
  pre.extraFsColorField == post.extraFsColorField &&
  pre.maxConstIdx == post.maxConstIdx &&
  pre.hasRuntimeConstWrites == post.hasRuntimeConstWrites &&
  pre.useDirectBanks == post.useDirectBanks &&
  pre.useCompactInt == post.useCompactInt &&
  pre.isRawBufferPull == post.isRawBufferPull &&
  pre.vertexDefaultStride == post.vertexDefaultStride &&
  pre.vertexStreamStrides == post.vertexStreamStrides

def computeReachableAux (m : IrModule) : Nat → List Nat → Array Bool → Array Bool
  | 0, _, vis => vis
  | _, [], vis => vis
  | fuel + 1, b :: rest, vis =>
    match m.blocks[b]? with
    | none => computeReachableAux m fuel rest vis
    | some bb =>
      let n := m.blocks.size
      let (vis', work') := (irTermSuccs bb.term).foldl
        (fun (acc : Array Bool × List Nat) s =>
          if s < n && !(acc.1.getD s false) then
            (acc.1.setIfInBounds s true, s :: acc.2)
          else acc)
        (vis, rest)
      computeReachableAux m fuel work' vis'

def computeReachable (m : IrModule) : Array Bool :=
  let n := m.blocks.size
  let vis := Array.replicate n false
  if n == 0 then vis
  else computeReachableAux m (n + 1) [0] (vis.setIfInBounds 0 true)

/-- Independently verifies the `domPre` dominator table: `0 ∈ dom(0)`, every
    block `b ∈ dom(b)`, and for every reachable edge `p -> q`, `dom(q) ⊆ dom(p) ∪ {q}`. -/
def checkDomTable (m : IrModule) (dom : Array (List Nat)) : Bool :=
  if dom.size != m.blocks.size then false
  else
    let reach := computeReachable m
    let entryOk := (dom.getD 0 []) == [0]
    let selfOk := (List.range m.blocks.size).all fun b =>
      !(reach.getD b false) || (dom.getD b []).contains b
    let edgeOk := (List.range m.blocks.size).all fun p =>
      if !(reach.getD p false) then true
      else match m.blocks[p]? with
        | none => false
        | some pbb =>
          let dp := dom.getD p []
          (irTermSuccs pbb.term).all fun q =>
            if q >= m.blocks.size then false
            else (dom.getD q []).all fun d => d == q || dp.contains d
    entryOk && selfOk && edgeOk

/-- Computes demanded lane mask check (Pass 3.75 soundness): every side-effecting
    instruction, branch condition, sample operand, and live `Phi` incoming value
    must have all required lanes marked in `demandedPost`. -/
def checkDemandedClosure (post : IrModule) (dem : Array Nat) : Bool :=
  if dem.size != post.insts.size then false
  else
    let reach := computeReachable post
    let reqOk := (List.range post.blocks.size).all fun b =>
      if !(reach.getD b false) then true
      else match post.blocks[b]? with
        | none => false
        | some bb =>
          let termOk := match bb.term with
            | .condBr c _ _ => (dem.getD c 0 &&& 0x1) != 0
            | _ => true
          let instOk := bb.insts.all fun idx =>
            match post.insts[idx]? with
            | none => false
            | some inst =>
              if inst.dead then true
              else
                let dmask := dem.getD idx 0
                match inst.payload with
                | .storeOutput _ v =>
                  let full := (1 <<< (irLanes post v)) - 1
                  (dem.getD v 0 &&& full) == full
                | .storeScratch _ i v m =>
                  let mMask := if m == 0xf then (1 <<< (irLanes post v)) - 1 else m
                  ((dem.getD i 0 &&& 0x1) != 0) && ((dem.getD v 0 &&& mMask) == mMask)
                | .discard (some c) => (dem.getD c 0 &&& 0x1) != 0
                | .discard none => true
                | _ =>
                  if dmask == 0 then true
                  else match inst.payload with
                    | .extractLane src l =>
                      (dem.getD src 0 &&& (1 <<< (l &&& 3))) != 0 || irLanes post src == 1
                    | .swizzle src l0 l1 l2 l3 ol =>
                      let ls := [l0, l1, l2, l3]
                      (List.range (min 4 ol)).all fun k =>
                        if (dmask &&& (1 <<< k)) == 0 then true
                        else if irLanes post src == 1 then (dem.getD src 0 &&& 0x1) != 0
                        else (dem.getD src 0 &&& (1 <<< ((ls.getD k 0) &&& 3))) != 0
                    | .constructVec e0 e1 e2 e3 cnt =>
                      let es := [e0, e1, e2, e3]
                      (List.range (min 4 cnt)).all fun k =>
                        if (dmask &&& (1 <<< k)) == 0 then true
                        else (dem.getD (es.getD k 0) 0 &&& 0x1) != 0
                    | .writeMaskMerge base val m =>
                      let bNeed := dmask &&& (15 - (m &&& 15))
                      let vNeed := dmask &&& (m &&& 15)
                      let bOk := bNeed == 0 || (dem.getD base 0 &&& bNeed) == bNeed || irLanes post base == 1
                      let vOk := vNeed == 0 || (dem.getD val 0 &&& vNeed) == vNeed || irLanes post val == 1
                      bOk && vOk
                    | .unaryOp _ src =>
                      (dem.getD src 0 &&& dmask) == dmask || irLanes post src == 1
                    | .binaryOp op lhs rhs =>
                      let opMask :=
                        match op with
                        | .dp2 => 0x3
                        | .dp3 | .crs => 0x7
                        | .dp4 => 0xf
                        | _ => dmask
                      ((dem.getD lhs 0 &&& opMask) == opMask || irLanes post lhs == 1) &&
                      ((dem.getD rhs 0 &&& opMask) == opMask || irLanes post rhs == 1)
                    | .ternaryOp .dp2Add a b c =>
                      ((dem.getD a 0 &&& 0x3) == 0x3 || irLanes post a == 1) &&
                      ((dem.getD b 0 &&& 0x3) == 0x3 || irLanes post b == 1) &&
                      ((dem.getD c 0 &&& 0x1) != 0)
                    | .ternaryOp .select a b c =>
                      let aOk := if irLanes post a == 1 then (dem.getD a 0 &&& 0x1) != 0
                                 else (dem.getD a 0 &&& dmask) == dmask
                      aOk &&
                      ((dem.getD b 0 &&& dmask) == dmask || irLanes post b == 1) &&
                      ((dem.getD c 0 &&& dmask) == dmask || irLanes post c == 1)
                    | .ternaryOp _ a b c =>
                      ((dem.getD a 0 &&& dmask) == dmask || irLanes post a == 1) &&
                      ((dem.getD b 0 &&& dmask) == dmask || irLanes post b == 1) &&
                      ((dem.getD c 0 &&& dmask) == dmask || irLanes post c == 1)
                    | .sampleTex _ _ coord bias ddx ddy _ _ _ bumpDelta =>
                      (dem.getD coord 0 != 0) &&
                      (match bias with | none => true | some b => dem.getD b 0 != 0) &&
                      (match ddx with | none => true | some d => dem.getD d 0 != 0) &&
                      (match ddy with | none => true | some d => dem.getD d 0 != 0) &&
                      (match bumpDelta with | none => true | some d => dem.getD d 0 != 0)
                    | .loadScratch _ i => (dem.getD i 0 &&& 0x1) != 0
                    | .loadConstFloat _ (some r) => (dem.getD r 0 &&& 0x1) != 0
                    | .phi inc =>
                      inc.all fun (_, v) => (dem.getD v 0 &&& dmask) == dmask
                    | _ => true
          termOk && instOk
    reqOk

def isPureLoadOrConst : IrPayload → Bool
  | .constFloat _ | .constFloat4 .. | .constInt _ | .constUInt _ | .constBool _
  | .loadInput _ | .loadConstFloat .. | .loadConstInt _ | .loadConstBool _
  | .loadRuntimeUniform .. | .loadFunctionConstant _ | .loadVertexStream .. => true
  | _ => false

/-- Tail-recursive lane router chase collapsing arbitrarily long `WMM`/`SWZ`/`EXT`/
    `VEC`/collapsed-`Phi` chains down to their defining `(instId, lane)` pair. -/
def chaseLane (m : IrModule) (phiCollapse : Nat → Option Nat) :
    Nat → Nat → Nat → Nat × Nat
  | 0, id, lane => (id, lane)
  | fuel + 1, id, lane =>
    match m.insts[id]? with
    | none => (id, lane)
    | some inst =>
      if inst.dead then (id, lane)
      else match inst.payload with
        | .writeMaskMerge base val mask =>
          let src := if (mask &&& (1 <<< lane)) != 0 then val else base
          chaseLane m phiCollapse fuel src (if irLanes m src == 1 then 0 else lane)
        | .swizzle src l0 l1 l2 l3 _ =>
          let sl := if irLanes m src == 1 then 0 else [l0, l1, l2, l3].getD lane 0
          chaseLane m phiCollapse fuel src sl
        | .extractLane src l =>
          let sl := if irLanes m src == 1 then 0 else l
          chaseLane m phiCollapse fuel src sl
        | .constructVec e0 e1 e2 e3 cnt =>
          if lane < cnt then
            chaseLane m phiCollapse fuel ([e0, e1, e2, e3].getD lane 0) 0
          else (id, lane)
        | .phi _ =>
          match phiCollapse id with
          | some v =>
            chaseLane m phiCollapse fuel v (if irLanes m v == 1 then 0 else lane)
          | none => (id, lane)
        | _ => (id, lane)

/-- Builds the lane-exact symbolic expression for `(id, lane)` after chasing
    zero-branching lane routers (`WMM`/`SWZ`/`EXT`/`VEC`/collapsed-`Phi`). -/
def symOfIrLane (mm : MathMode) (m : IrModule)
    (phiCollapse : Nat → Option Nat := fun _ => none)
    (stopAt : Nat → Bool := fun _ => false)
    (isRoot : Bool := true)
    (stopBeforeChase : Bool := false) : Nat → Nat → Nat → SymS
  | 0, id, lane =>
    if stopBeforeChase && !isRoot && stopAt id then
      match m.insts[id]? with
      | some inst => if !inst.dead && !isPureLoadOrConst inst.payload then .leaf (.var id lane)
                     else let (cid, cl) := chaseLane m phiCollapse 64 id lane; .leaf (.var cid cl)
      | none => let (cid, cl) := chaseLane m phiCollapse 64 id lane; .leaf (.var cid cl)
    else
      let (cid, cl) := chaseLane m phiCollapse 64 id lane
      .leaf (.var cid cl)
  | depth + 1, id, lane =>
    let stopNow :=
      if stopBeforeChase && !isRoot && stopAt id then
        match m.insts[id]? with
        | some inst => !inst.dead && !isPureLoadOrConst inst.payload
        | none => false
      else false
    if stopNow then .leaf (.var id lane)
    else
    let (cid, cl) := chaseLane m phiCollapse 64 id lane
    match m.insts[cid]? with
    | none => sUndef
    | some inst =>
      if inst.dead then sUndef
      else if !isRoot && stopAt cid && !isPureLoadOrConst inst.payload then
        .leaf (.var cid cl)
      else
        let getL := fun (x l : Nat) =>
          let xl := if irLanes m x == 1 then 0 else l
          symOfIrLane mm m phiCollapse stopAt false stopBeforeChase depth x xl
        match inst.payload with
        | .constFloat b => .leaf (.f32 b)
        | .constFloat4 x0 x1 x2 x3 => .leaf (.f32 ([x0, x1, x2, x3].getD cl 0))
        | .constInt w => .leaf (.i32 w)
        | .constUInt w => .leaf (.i32 w)
        | .constBool b => .leaf (.bool b)
        | .loadInput iid => .leaf (.input iid cl)
        | .loadConstFloat idx none =>
          if !m.hasRuntimeConstWrites then
            match lookupDefFloat m.defFloats idx with
            | some dv =>
              match dv.getD cl .vUndef with
              | .vF32 b => .leaf (.f32 b)
              | _ => .constFloat (.leaf (.i32 (UInt32.ofNat idx))) cl
            | none => .constFloat (.leaf (.i32 (UInt32.ofNat idx))) cl
          else .constFloat (.leaf (.i32 (UInt32.ofNat idx))) cl
        | .loadConstFloat idx (some rel) =>
          .constFloat (.bin (.ibin .add) (.leaf (.i32 (UInt32.ofNat idx))) (getL rel 0)) cl
        | .loadConstInt idx => .leaf (.constInt idx cl)
        | .loadConstBool idx =>
          let src := if m.isVs then RuntimeUniformSource.drawVolatile else .fsVolatile
          let maskU := symBitcastToI32 (.leaf (.runtimeUniform src 0 3))
          symIcmp .ne
            (symIbin .and (symIbin .lshr maskU (sI32 (UInt32.ofNat (idx &&& 31)))) (sI32 1))
            (sI32 0)
        | .loadRuntimeUniform src field idx =>
          (symLoadRuntimeUniform src field idx).getD cl sUndef
        | .loadFunctionConstant fcId => .leaf (.funcConst fcId)
        | .loadVertexStream stream offsetBytes d3dType _ _ =>
          (symVertexStreamDecode mm m.toCfg stream offsetBytes d3dType).getD cl sUndef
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
          | none => .leaf (.var cid cl)
          | some u => .un u (getL src cl)
        | .binaryOp op lhs rhs =>
          let fm := (mm == .fastMath)
          let lhsSc := (m.insts[lhs]?.map (·.ty.scalar)).getD .float32
          let isInt := lhsSc == .int32 || lhsSc == .uint32
          let isUint := lhsSc == .uint32
          match op with
          | .dp2 => .dot2 (getL lhs 0) (getL lhs 1) (getL rhs 0) (getL rhs 1)
          | .dp3 => .dot3 (getL lhs 0) (getL lhs 1) (getL lhs 2)
                          (getL rhs 0) (getL rhs 1) (getL rhs 2)
          | .dp4 => .dot4 (getL lhs 0) (getL lhs 1) (getL lhs 2) (getL lhs 3)
                          (getL rhs 0) (getL rhs 1) (getL rhs 2) (getL rhs 3)
          | _ =>
            let bop : Option SymBinaryOp :=
              if isInt then
                match op with
                | .add => some (.ibin .add) | .sub => some (.ibin .sub) | .mul => some (.ibin .mul)
                | .eq => some (.icmp .eq) | .ne => some (.icmp .ne)
                | .lt => some (.icmp (if isUint then .ult else .slt))
                | .le => some (.icmp (if isUint then .ule else .sle))
                | .gt => some (.icmp (if isUint then .ugt else .sgt))
                | .ge => some (.icmp (if isUint then .uge else .sge))
                | .bitAnd => some (.ibin .and) | .shr => some (.ibin .lshr)
                | _ => none
              else
                match op with
                | .add => some (.fbin .add fm) | .sub => some (.fbin .sub fm)
                | .mul => some (.fbin .mul fm) | .div => some (.fbin .div fm)
                | .min => some .fmin | .max => some .fmax | .pow => some .pow
                | .slt => some .slt | .sge => some .sge
                | .eq => some (.fcmp .oeq) | .ne => some (.fcmp .une)
                | .gt => some (.fcmp .ogt) | .ge => some (.fcmp .oge)
                | .lt => some (.fcmp .olt) | .le => some (.fcmp .ole)
                | .and => some .bAnd | .or => some .bOr
                | _ => none
            match bop with
            | none => .leaf (.var cid cl)
            | some bo => .bin bo (getL lhs cl) (getL rhs cl)
        | .ternaryOp op a b c =>
          match op with
          | .mad => .tri .fma (getL a cl) (getL b cl) (getL c cl)
          | .lrp => .tri .lrp (getL a cl) (getL b cl) (getL c cl)
          | .cmp => .tri .cmp (getL a cl) (getL b cl) (getL c cl)
          | .cnd => .tri .cnd (getL a cl) (getL b cl) (getL c cl)
          | .select => .tri .select (getL a cl) (getL b cl) (getL c cl)
          | .dp2Add =>
            .bin (.fbin .add (mm == .fastMath))
                 (.dot2 (getL a 0) (getL a 1) (getL b 0) (getL b 1))
                 (getL c 0)
        | _ => .leaf (.var cid cl)

/-- Checks whether a `postIr` instruction's demanded lanes match a `preIr` value
    after mapping leaf vars through `postToPreVal` and applying `normOptSymS`. -/
def substPostVars (mapVal : Array (Option Nat)) : SymS → SymS
  | .leaf (.var id l) =>
    match mapVal[id]?.join with
    | some preId => .leaf (.var preId l)
    | none => .leaf (.var id l)
  | .leaf l => .leaf l
  | .un op a => .un op (substPostVars mapVal a)
  | .bin op a b => .bin op (substPostVars mapVal a) (substPostVars mapVal b)
  | .tri op a b c => .tri op (substPostVars mapVal a) (substPostVars mapVal b) (substPostVars mapVal c)
  | .dot2 a0 a1 b0 b1 =>
    .dot2 (substPostVars mapVal a0) (substPostVars mapVal a1)
          (substPostVars mapVal b0) (substPostVars mapVal b1)
  | .dot3 a0 a1 a2 b0 b1 b2 =>
    .dot3 (substPostVars mapVal a0) (substPostVars mapVal a1) (substPostVars mapVal a2)
          (substPostVars mapVal b0) (substPostVars mapVal b1) (substPostVars mapVal b2)
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3 =>
    .dot4 (substPostVars mapVal a0) (substPostVars mapVal a1) (substPostVars mapVal a2) (substPostVars mapVal a3)
          (substPostVars mapVal b0) (substPostVars mapVal b1) (substPostVars mapVal b2) (substPostVars mapVal b3)
  | .constFloat idx l => .constFloat (substPostVars mapVal idx) l
  | .rawStreamLoad s off t => .rawStreamLoad s (substPostVars mapVal off) t
  | .scratchLoad sid ver idx l => .scratchLoad sid ver (substPostVars mapVal idx) l
  | .sample m c0 c1 c2 c3 cl b hb sr hs d0 d1 d2 d3 d4 d5 dl =>
    .sample m (substPostVars mapVal c0) (substPostVars mapVal c1)
      (substPostVars mapVal c2) (substPostVars mapVal c3) cl
      (substPostVars mapVal b) hb (substPostVars mapVal sr) hs
      (substPostVars mapVal d0) (substPostVars mapVal d1) (substPostVars mapVal d2)
      (substPostVars mapVal d3) (substPostVars mapVal d4) (substPostVars mapVal d5) dl

/-- Checks whether a symbolic scalar folds to constant boolean `expected` under
    `normOptSymS`, with an optional dead-branch-aware `Phi` collapse table. -/
def provesConstBoolWith (phiCollapse : Nat → Option Nat) (vlk : Nat → Nat → Nat)
    (mm : MathMode) (preIr : IrModule) (id : Nat) (expected : Bool) : Bool :=
  (normOptSymS vlk mm (symOfIrLane mm preIr phiCollapse (fun _ => false) true false 10 id 0) ==
    .leaf (.bool expected)) ||
  (normOptSymS vlk mm (symOfIrLane mm preIr phiCollapse (fun _ => false) true false 18 id 0) ==
    .leaf (.bool expected))

/-- Checks whether a symbolic scalar folds to constant boolean `expected` under `normOptSymS`. -/
def provesConstBool (vlk : Nat → Nat → Nat) (mm : MathMode) (preIr : IrModule)
    (id : Nat) (expected : Bool) : Bool :=
  provesConstBoolWith (fun _ => none) vlk mm preIr id expected

private def computeReachableLiveAux (m : IrModule) (liveSuccs : Nat → List Nat) :
    Nat → List Nat → Array Bool → Array Bool
  | 0, _, vis => vis
  | _, [], vis => vis
  | fuel + 1, b :: rest, vis =>
    let n := m.blocks.size
    let (vis', work') := (liveSuccs b).foldl
      (fun (acc : Array Bool × List Nat) s =>
        if s < n && !(acc.1.getD s false) then
          (acc.1.setIfInBounds s true, s :: acc.2)
        else acc)
      (vis, rest)
    computeReachableLiveAux m liveSuccs fuel work' vis'

/-- Pure 2-iteration dead-branch-aware pre-IR `Phi` collapse table: collapses
    single-incoming `Phi`s and `Phi`s whose live reachable incoming edges all
    carry the same value ID (never collapsing self-loops). -/
def computePrePhiCollapse (vlk : Nat → Nat → Nat) (mm : MathMode) (preIr : IrModule) :
    Nat → Option Nat :=
  let nInst := preIr.insts.size
  let nBlk := preIr.blocks.size
  let instBlock : Array Nat :=
    (List.range nBlk).foldl (fun acc b =>
      match preIr.blocks[b]? with
      | none => acc
      | some bb => bb.insts.foldl (fun a id => a.setIfInBounds id b) acc)
      (Array.replicate nInst 0)
  let phiTab0 : Array (Option Nat) :=
    (List.range nInst).foldl (fun acc id =>
      match preIr.insts[id]? with
      | some inst =>
        if inst.dead then acc
        else match inst.payload with
          | .phi [(_, v)] => if v != id then acc.setIfInBounds id (some v) else acc
          | _ => acc
      | none => acc)
      (Array.replicate nInst none)
  let refine (curTab : Array (Option Nat)) : Array (Option Nat) :=
    let curFn : Nat → Option Nat := fun id => curTab.getD id none
    let liveSuccs (b : Nat) : List Nat :=
      match preIr.blocks[b]? with
      | none => []
      | some bb =>
        match bb.term with
        | .ret => []
        | .br t => [t]
        | .condBr c t e =>
          if provesConstBoolWith curFn vlk mm preIr c true then [t]
          else if provesConstBoolWith curFn vlk mm preIr c false then [e]
          else [t, e]
    let reachLive : Array Bool :=
      if nBlk == 0 then #[]
      else computeReachableLiveAux preIr liveSuccs (nBlk + 1) [0]
             ((Array.replicate nBlk false).setIfInBounds 0 true)
    (List.range nInst).foldl (fun acc id =>
      match preIr.insts[id]? with
      | some inst =>
        if inst.dead then acc
        else match inst.payload with
          | .phi inc =>
            let b := instBlock.getD id 0
            let liveInc := inc.filter fun (p, _) =>
              reachLive.getD p false && (liveSuccs p).contains b
            match liveInc with
            | (_, v0) :: rest =>
              if v0 != id && rest.all (fun e => e.2 == v0) then
                acc.setIfInBounds id (some v0)
              else acc
            | [] => acc
          | _ => acc
      | none => acc)
      curTab
  let phiTab1 := refine phiTab0
  let phiTab2 := refine phiTab1
  fun id => phiTab2.getD id none

private theorem eq_of_bne_false {α : Type} [BEq α] [LawfulBEq α] {a b : α}
    (h : (a != b) = false) : a = b := by
  cases hb : (a == b) with
  | true => exact beq_iff_eq.mp hb
  | false => simp [bne, hb] at h

/-- Fast structural payload check: true iff `preInst` and `postInst` compute the
    exact same operation after mapping operand IDs through `postToPreVal`. -/
def samePayloadMapped (mapVal : Array (Option Nat)) (preP postP : IrPayload) : Bool :=
  let eqV := fun (postV preV : Nat) => mapVal[postV]?.join == some preV
  let eqOptV := fun (postOpt preOpt : Option Nat) =>
    match postOpt, preOpt with
    | none, none => true
    | some pv, some rv => eqV pv rv
    | _, _ => false
  match preP, postP with
  | .constFloat a, .constFloat b => a == b
  | .constFloat4 a0 a1 a2 a3, .constFloat4 b0 b1 b2 b3 =>
    a0 == b0 && a1 == b1 && a2 == b2 && a3 == b3
  | .constInt a, .constInt b => a == b
  | .constUInt a, .constUInt b => a == b
  | .constBool a, .constBool b => a == b
  | .loadInput a, .loadInput b => a == b
  | .loadConstFloat i1 r1, .loadConstFloat i2 r2 => i1 == i2 && eqOptV r2 r1
  | .loadConstInt a, .loadConstInt b => a == b
  | .loadConstBool a, .loadConstBool b => a == b
  | .loadScratch s1 i1, .loadScratch s2 i2 => s1 == s2 && eqV i2 i1
  | .unaryOp o1 s1, .unaryOp o2 s2 => o1 == o2 && eqV s2 s1
  | .binaryOp o1 l1 r1, .binaryOp o2 l2 r2 => o1 == o2 && eqV l2 l1 && eqV r2 r1
  | .ternaryOp o1 a1 b1 c1, .ternaryOp o2 a2 b2 c2 =>
    o1 == o2 && eqV a2 a1 && eqV b2 b1 && eqV c2 c1
  | .swizzle s1 x1 y1 z1 w1 ol1, .swizzle s2 x2 y2 z2 w2 ol2 =>
    eqV s2 s1 && x1 == x2 && y1 == y2 && z1 == z2 && w1 == w2 && ol1 == ol2
  | .extractLane s1 l1, .extractLane s2 l2 => eqV s2 s1 && l1 == l2
  | .constructVec a1 b1 c1 d1 n1, .constructVec a2 b2 c2 d2 n2 =>
    n1 == n2 &&
    (List.range (min 4 n1)).all fun k =>
      eqV ([a2, b2, c2, d2].getD k 0) ([a1, b1, c1, d1].getD k 0)
  | .writeMaskMerge b1 v1 m1, .writeMaskMerge b2 v2 m2 =>
    m1 == m2 && eqV b2 b1 && eqV v2 v1
  | .sampleTex s1 k1 c1 bi1 dx1 dy1 pr1 fl1 ap1 bd1,
    .sampleTex s2 k2 c2 bi2 dx2 dy2 pr2 fl2 ap2 bd2 =>
    s1 == s2 && k1 == k2 && eqV c2 c1 && eqOptV bi2 bi1 &&
    eqOptV dx2 dx1 && eqOptV dy2 dy1 && pr1 == pr2 && fl1 == fl2 &&
    ap1 == ap2 && eqOptV bd2 bd1
  | .loadRuntimeUniform s1 f1 i1, .loadRuntimeUniform s2 f2 i2 =>
    s1 == s2 && f1 == f2 && i1 == i2
  | .loadFunctionConstant a, .loadFunctionConstant b => a == b
  | .loadVertexStream s1 o1 d1 st1 i1, .loadVertexStream s2 o2 d2 st2 i2 =>
    s1 == s2 && o1 == o2 && d1 == d2 && st1 == st2 && i1 == i2
  | _, _ => false

/-- Local extension of `Dxmt9AirValidator.computeVlkStep` adding chased self-dot
    non-negativity (`dp2/3/4(x, x) >= 0`) and packed `[lb, ubLe1]` intervals. -/
def computeOptVlkStep (m : IrModule) (cur : Array (Array Nat)) : Array (Array Nat) :=
  let sameChasedLane (a b l : Nat) : Bool :=
    chaseLane m (fun _ => none) 64 a (if irLanes m a == 1 then 0 else l) ==
    chaseLane m (fun _ => none) 64 b (if irLanes m b == 1 then 0 else l)
  let sameChasedDot (a b n : Nat) : Bool :=
    (List.range n).all fun k => sameChasedLane a b k
  let isChasedConstOne (a l : Nat) : Bool :=
    let (cid, cl) := chaseLane m (fun _ => none) 64 a (if irLanes m a == 1 then 0 else l)
    match m.insts[cid]? with
    | some inst =>
      if inst.dead || !inst.ty.isFloat then false
      else match inst.payload with
        | .constFloat b => b == bitsOneF32
        | .constFloat4 x y z w => [x, y, z, w].getD cl 0 == bitsOneF32
        | _ => false
    | none => false
  (List.range m.insts.size).foldl (fun acc id =>
    let fn := vlkAt acc
    match m.insts[id]? with
    | none => acc
    | some inst =>
      if inst.dead || !inst.ty.isFloat then acc
      else
        let row : Array Nat := (List.range inst.ty.lanes).toArray.map fun lane =>
          match inst.payload with
          | .constFloat b =>
            mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0) (f32BitsLe1 b)
          | .constFloat4 x y z w =>
            let b := [x, y, z, w].getD lane 0
            mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0) (f32BitsLe1 b)
          | .loadConstFloat idx none =>
            if !m.hasRuntimeConstWrites then
              match lookupDefFloat m.defFloats idx with
              | some dv =>
                match dv.getD lane .vUndef with
                | .vF32 b =>
                  mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0) (f32BitsLe1 b)
                | _ => 0
              | none => 0
            else 0
          | .unaryOp .saturate _ | .unaryOp .frc _ => mkVlk 1 true
          | .unaryOp .abs _ | .unaryOp .exp2 _ | .unaryOp .exp _ => mkVlk 1 false
          | .unaryOp .sqrt src => mkVlk (if vlkLb (fn src lane) ≥ 1 then 1 else 0) false
          | .unaryOp .rsq src | .unaryOp .rcp src => mkVlk (if vlkLb (fn src lane) == 2 then 1 else 0) false
          | .binaryOp .slt _ _ | .binaryOp .sge _ _ => mkVlk 1 true
          | .binaryOp .dp2 l r => if sameChasedDot l r 2 then mkVlk 1 false else 0
          | .binaryOp .dp3 l r => if sameChasedDot l r 3 then mkVlk 1 false else 0
          | .binaryOp .dp4 l r => if sameChasedDot l r 4 then mkVlk 1 false else 0
          | .binaryOp .mul l r =>
            let ia := fn l lane; let ib := fn r lane
            let lb := if sameChasedLane l r lane || (vlkLb ia ≥ 1 && vlkLb ib ≥ 1) then 1 else 0
            let ub := vlkLb ia ≥ 1 && vlkUbLe1 ia && vlkLb ib ≥ 1 && vlkUbLe1 ib
            mkVlk lb ub
          | .binaryOp .add l r =>
            let la := vlkLb (fn l lane); let lb := vlkLb (fn r lane)
            if (la == 2 && lb ≥ 1) || (la ≥ 1 && lb == 2) then mkVlk 2 false
            else if la ≥ 1 && lb ≥ 1 then mkVlk 1 false
            else 0
          | .binaryOp .sub l r =>
            if isChasedConstOne l lane then
              let ir := fn r lane
              mkVlk (if vlkUbLe1 ir then 1 else 0) (vlkLb ir ≥ 1)
            else 0
          | .binaryOp .max l r =>
            let ia := fn l lane; let ib := fn r lane
            mkVlk (max (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia && vlkUbLe1 ib)
          | .binaryOp .min l r =>
            let ia := fn l lane; let ib := fn r lane
            mkVlk (min (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia || vlkUbLe1 ib)
          | .ternaryOp .dp2Add a b c =>
            if sameChasedDot a b 2 && vlkLb (fn c 0) ≥ 1 then mkVlk 1 false else 0
          | .ternaryOp .mad a b c =>
            let lc := vlkLb (fn c lane)
            let pos := sameChasedLane a b lane || (vlkLb (fn a lane) ≥ 1 && vlkLb (fn b lane) ≥ 1)
            if lc == 2 then (if pos then mkVlk 2 false else 0)
            else if lc ≥ 1 then (if pos then mkVlk 1 false else 0)
            else 0
          | .ternaryOp .lrp t b c =>
            let it := fn t lane
            if vlkLb it ≥ 1 && vlkUbLe1 it then vlkJoin (fn b lane) (fn c lane) else 0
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

def computeOptVlkAux (m : IrModule) : Nat → Array (Array Nat) → Array (Array Nat)
  | 0, cur => cur
  | k + 1, cur => computeOptVlkAux m k (computeOptVlkStep m cur)

def computeOptVlk (m : IrModule) : Nat → Nat → Nat :=
  vlkAt (computeOptVlkAux m 4 (Array.replicate m.insts.size #[]))

private def isCommutativeBin : BinaryKind → Bool
  | .add | .mul | .min | .max | .dp2 | .dp3 | .dp4 | .eq | .ne
  | .and | .bitAnd | .or => true
  | _ => false

private def isUnaryFusion (m : IrModule) (id : Nat) : Bool :=
  match m.insts[id]? with
  | some inst =>
    if inst.dead then false
    else match inst.payload with
      | .unaryOp .rsq _ | .unaryOp .abs _ | .unaryOp .neg _ | .unaryOp .saturate _ => true
      | _ => false
  | none => false

private def isLaneRouter : IrPayload → Bool
  | .writeMaskMerge .. | .swizzle .. | .extractLane .. | .constructVec .. => true
  | _ => false

/-- Per-lane semantic equivalence after chasing zero-branching lane routers:
    1. O(1) direct `postToPreVal` hit.
    2. Bounded per-lane structural operand congruence (`cgFuel`).
    3. Anchor-stopped `symOfIrLane` (`depth = 8`).
    4. Unary-fusion anchor-piercing `symOfIrLane` (`depth = 8`).
    5. Bounded full pure `symOfIrLane` (`depth = 8`). -/
def checkOptLaneEquiv (vlk : Nat → Nat → Nat) (mm : MathMode)
    (preIr postIr : IrModule) (mapVal : Array (Option Nat))
    (prePhiCollapse : Nat → Option Nat) (isPreAnchor isPreAnchorNonRouter : Nat → Bool) :
    Nat → Nat → Nat → Nat → Nat → Bool → Bool
  | cgFuel, preId, preLane, postId, postLane, allowDirectMap =>
    let (rId0, rL0) := chaseLane preIr (fun _ => none) 64 preId preLane
    let (pId, pL) := chaseLane postIr (fun _ => none) 64 postId postLane
    let canDirect := allowDirectMap || pId != postId
    if canDirect && mapVal[pId]?.join == some rId0 && pL == rL0 then true
    else
      let (rId, rL) := chaseLane preIr prePhiCollapse 64 rId0 rL0
      if canDirect && mapVal[pId]?.join == some rId && pL == rL then true
      else
      let cmpWith := fun (stopPre : Nat → Bool) (stopPost : Nat → Bool)
                         (postIsRoot : Bool) (stopBeforeChase : Bool) (depth : Nat) =>
        let rs := symOfIrLane mm preIr prePhiCollapse stopPre true stopBeforeChase depth rId rL
        let ps := symOfIrLane mm postIr (fun _ => none) stopPost postIsRoot stopBeforeChase depth pId pL
        optSymEquiv vlk mm rs (substPostVars mapVal ps)
      let stopPostFn := fun p => (mapVal[p]?.join).isSome
      let stopPreFusion := fun id => isPreAnchor id && !isUnaryFusion preIr id
      let stopPreFusionNR := fun id => isPreAnchorNonRouter id && !isUnaryFusion preIr id
      let stopPostFusion := fun p => (mapVal[p]?.join).isSome && !isUnaryFusion postIr p
      let congrOk :=
        match cgFuel with
        | 0 => false
        | f + 1 =>
          let recL := fun (a al b bl : Nat) =>
            let aL := if irLanes preIr a == 1 then 0 else al
            let bL := if irLanes postIr b == 1 then 0 else bl
            checkOptLaneEquiv vlk mm preIr postIr mapVal prePhiCollapse isPreAnchor
              isPreAnchorNonRouter f a aL b bL true
          let recAll := fun (a b n : Nat) =>
            (List.range n).all fun k => recL a k b k
          let recOptAll := fun (aOpt bOpt : Option Nat) =>
            match aOpt, bOpt with
            | none, none => true
            | some a, some b => recAll a b (irLanes postIr b)
            | _, _ => false
          match preIr.insts[rId]?, postIr.insts[pId]? with
            | some ri, some pi =>
              if ri.dead || pi.dead || ri.ty.scalar != pi.ty.scalar then false
              else match ri.payload, pi.payload with
                | .loadConstFloat i1 r1, .loadConstFloat i2 r2 =>
                  rL == pL && i1 == i2 &&
                  (match r1, r2 with
                   | none, none => true
                   | some a, some b => recL a 0 b 0
                   | _, _ => false)
                | .unaryOp o1 s1, .unaryOp o2 s2 =>
                  o1 == o2 && recL s1 rL s2 pL
                | .binaryOp o1 l1 rr1, .binaryOp o2 l2 rr2 =>
                  if o1 != o2 then false
                  else match o1 with
                    | .dp2 =>
                      (recAll l1 l2 2 && recAll rr1 rr2 2) ||
                      (recAll l1 rr2 2 && recAll rr1 l2 2)
                    | .dp3 =>
                      (recAll l1 l2 3 && recAll rr1 rr2 3) ||
                      (recAll l1 rr2 3 && recAll rr1 l2 3)
                    | .dp4 =>
                      (recAll l1 l2 4 && recAll rr1 rr2 4) ||
                      (recAll l1 rr2 4 && recAll rr1 l2 4)
                    | .crs => rL == pL && recAll l1 l2 3 && recAll rr1 rr2 3
                    | _ =>
                      (recL l1 rL l2 pL && recL rr1 rL rr2 pL) ||
                      (isCommutativeBin o1 && recL l1 rL rr2 pL && recL rr1 rL l2 pL)
                | .ternaryOp o1 a1 b1 c1, .ternaryOp o2 a2 b2 c2 =>
                  if o1 != o2 then false
                  else match o1 with
                    | .dp2Add =>
                      ((recAll a1 a2 2 && recAll b1 b2 2) ||
                       (recAll a1 b2 2 && recAll b1 a2 2)) &&
                      recL c1 0 c2 0
                    | .mad =>
                      ((recL a1 rL a2 pL && recL b1 rL b2 pL) ||
                       (recL a1 rL b2 pL && recL b1 rL a2 pL)) &&
                      recL c1 rL c2 pL
                    | _ =>
                      recL a1 rL a2 pL && recL b1 rL b2 pL && recL c1 rL c2 pL
                | .sampleTex s1 k1 c1 bi1 dx1 dy1 pr1 fl1 ap1 bd1,
                  .sampleTex s2 k2 c2 bi2 dx2 dy2 pr2 fl2 ap2 bd2 =>
                  rL == pL && s1 == s2 && k1 == k2 && pr1 == pr2 && fl1 == fl2 &&
                  ap1 == ap2 &&
                  recAll c1 c2 (irLanes postIr c2) &&
                  recOptAll bi1 bi2 && recOptAll dx1 dx2 && recOptAll dy1 dy2 &&
                  recOptAll bd1 bd2
                | _, _ => false
            | _, _ => false
      if congrOk then true
      else if cmpWith isPreAnchor stopPostFn (!canDirect) false 8 then true
      else if canDirect && cmpWith isPreAnchor stopPostFn true false 8 then true
      else if cmpWith isPreAnchorNonRouter stopPostFn (!canDirect) false 8 then true
      else if canDirect && cmpWith isPreAnchorNonRouter stopPostFn true false 8 then true
      else if cmpWith stopPreFusionNR stopPostFusion (!canDirect) false 8 then true
      else if canDirect && cmpWith stopPreFusionNR stopPostFusion true false 8 then true
      else if cmpWith isPreAnchor stopPostFn (!canDirect) true 8 then true
      else if canDirect && cmpWith isPreAnchor stopPostFn true true 8 then true
      else if cmpWith stopPreFusion stopPostFusion (!canDirect) false 8 then true
      else if canDirect && cmpWith stopPreFusion stopPostFusion true false 8 then true
      else if cmpWith (fun _ => false) (fun _ => false) true false 8 then true
      else cmpWith (fun _ => false) (fun _ => false) true false 16

/-- Checks semantic equivalence of `(preId, postId)` across all demanded lanes
    using `checkOptLaneEquiv`. -/
def checkOptValPairEquiv (vlk : Nat → Nat → Nat) (mm : MathMode)
    (preIr postIr : IrModule) (mapVal : Array (Option Nat))
    (prePhiCollapse : Nat → Option Nat) (isPreAnchor isPreAnchorNonRouter : Nat → Bool)
    (cgFuel preId postId dmask lanes : Nat) (allowDirectMap : Bool) : Bool :=
  (List.range (min 4 lanes)).all fun l =>
    if (dmask &&& (1 <<< l)) == 0 then true
    else checkOptLaneEquiv vlk mm preIr postIr mapVal prePhiCollapse isPreAnchor
           isPreAnchorNonRouter cgFuel preId l postId l allowDirectMap

/-- Checks value parity on all demanded lanes between `preIr[preId]` and
    `postIr[pIdx]` using an O(1) structural fast-path followed by
    `checkOptValPairEquiv` (structural congruence, anchor-stopped, bounded unfold). -/
def checkOptValEquiv (vlk : Nat → Nat → Nat) (mm : MathMode)
    (preIr postIr : IrModule) (mapVal : Array (Option Nat))
    (prePhiCollapse : Nat → Option Nat) (isPreAnchor isPreAnchorNonRouter : Nat → Bool)
    (preId pIdx dmask : Nat) (ri pi : IrInst) : Bool :=
  if samePayloadMapped mapVal ri.payload pi.payload then true
  else checkOptValPairEquiv vlk mm preIr postIr mapVal prePhiCollapse isPreAnchor
         isPreAnchorNonRouter 4 preId pIdx dmask pi.ty.lanes false

/-- Checks live `Phi` incoming-edge correspondence between `postIr[pIdx]` and
    `preIr[preId]` for every reachable predecessor of `pb` in `postIr`. -/
def checkOptPhiEquiv (vlk : Nat → Nat → Nat) (mm : MathMode)
    (preIr postIr : IrModule) (reachPost : Array Bool)
    (mapBlk : Array Nat) (mapVal : Array (Option Nat))
    (prePhiCollapse : Nat → Option Nat) (isPreAnchor isPreAnchorNonRouter : Nat → Bool)
    (_pb dmask : Nat) (preInc postInc : List (Nat × Nat)) : Bool :=
  postInc.all fun (pPred, pVal) =>
    if !(reachPost.getD pPred false) then true
    else
      let prePred := mapBlk.getD pPred 999999
      match preInc.find? (fun e => e.1 == prePred) with
      | none => false
      | some (_, preVal) =>
        checkOptValPairEquiv vlk mm preIr postIr mapVal prePhiCollapse isPreAnchor
          isPreAnchorNonRouter 4 preVal pVal dmask (irLanes postIr pVal) true

private def optNonPhiOperands : IrPayload → List Nat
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

private def optListIntersect (a b : List Nat) : List Nat :=
  a.filter fun x => b.contains x

private def computeOptDomAux (n : Nat) (preds : Array (List Nat)) (reach : Array Bool) :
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
            let inter := pRest.foldl (fun d p => optListIntersect d (acc.1.getD p [])) (acc.1.getD p0 [])
            let filtered := (acc.1.getD b []).filter fun x => x == b || inter.contains x
            if filtered.contains b then filtered else b :: filtered
        if newDom.length != (acc.1.getD b []).length then
          (acc.1.setIfInBounds b newDom, true)
        else acc) (dom, false)
    if changed then computeOptDomAux n preds reach fuel dom' else dom'

private def computeOptDominators (ir : IrModule) (reach : Array Bool) : Array (List Nat) :=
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
  computeOptDomAux n preds reach (n * n + 1) init

/-- Full SSA well-formedness & dominance check shared by `OptValidator` (`F27`)
    and `AbiValidator` (`F26`). Forbids intra-block use-before-def, unplaced
    referenced operands, cross-block non-dominating uses, and non-phi cycles. -/
def checkIrSsaWellFormed (label : String) (ir : IrModule) : Except String Unit := do
  if ir.blocks.isEmpty then throw s!"{label}: ir has no blocks"
  let mut instToBlock : Array (Option Nat) := Array.replicate ir.insts.size none
  let mut instPos : Array (Option Nat) := Array.replicate ir.insts.size none
  for b in List.range ir.blocks.size do
    match ir.blocks[b]? with
    | none => throw s!"{label}: missing block {b}"
    | some bb =>
      if bb.id != b then throw s!"{label}: block id mismatch at {b}"
      let mut seenNonPhi := false
      let mut pos := 0
      for idx in bb.insts do
        match ir.insts[idx]? with
        | none => throw s!"{label}: block {b} inst {idx} out of bounds"
        | some inst =>
          if !inst.dead && inst.result != idx then
            throw s!"{label}: inst {idx} result id mismatch {inst.result}"
          if instToBlock[idx]?.join.isSome then
            throw s!"{label}: inst {idx} placed in multiple blocks"
          instToBlock := instToBlock.set! idx (some b)
          instPos := instPos.set! idx (some pos)
          if !inst.dead then
            match inst.payload with
            | .phi _ =>
              if b == 0 then throw s!"{label}: entry block 0 contains live phi {idx}"
              if seenNonPhi then throw s!"{label}: block {b} phi {idx} after non-phi"
            | _ => seenNonPhi := true
          pos := pos + 1
  let reach := computeReachable ir
  let dom := computeOptDominators ir reach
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
                | none => throw s!"{label}: phi {idx} pred block {pred} out of bounds"
                | some pbb =>
                  if !(irTermSuccs pbb.term).contains b then
                    throw s!"{label}: phi {idx} pred {pred} does not branch to block {b}"
                match ir.insts[val]? with
                | none => throw s!"{label}: phi {idx} incoming val {val} out of bounds"
                | some vInst =>
                  if vInst.dead then throw s!"{label}: phi {idx} incoming val {val} is dead"
                  if bReach && reach.getD pred false then
                    match instToBlock[val]?.join with
                    | none => throw s!"{label}: phi {idx} incoming val {val} is unplaced"
                    | some vb =>
                      if !dominates vb pred then
                        throw s!"{label}: phi {idx} incoming val {val} in block {vb} does not dominate pred {pred}"
            | pay =>
              for u in optNonPhiOperands pay do
                match ir.insts[u]? with
                | none => throw s!"{label}: inst {idx} operand {u} out of bounds"
                | some uInst =>
                  if uInst.dead then throw s!"{label}: inst {idx} references dead operand {u}"
                  match instToBlock[u]?.join with
                  | none => throw s!"{label}: inst {idx} operand {u} is unplaced"
                  | some ub =>
                    if ub == b then
                      match instPos[u]?.join with
                      | some up =>
                        if up >= pos then
                          throw s!"{label}: block {b} intra-block use-before-def/cycle: {idx} uses {u}"
                      | none => throw s!"{label}: block {b} missing pos for {u}"
                    else if bReach && !dominates ub b then
                      throw s!"{label}: inst {idx} in block {b} operand {u} in block {ub} does not dominate use"
        pos := pos + 1
      match bb.term with
      | .ret => pure ()
      | .br t =>
        if t >= ir.blocks.size then throw s!"{label}: block {b} br target {t} out of bounds"
      | .condBr c t e =>
        if t >= ir.blocks.size || e >= ir.blocks.size then
          throw s!"{label}: block {b} condBr target out of bounds"
        match ir.insts[c]? with
        | none => throw s!"{label}: block {b} condBr cond {c} out of bounds"
        | some cInst =>
          if cInst.dead then throw s!"{label}: block {b} condBr cond {c} is dead"
          match instToBlock[c]?.join with
          | none => throw s!"{label}: block {b} condBr cond {c} is unplaced"
          | some cb =>
            if bReach && !dominates cb b then
              throw s!"{label}: block {b} condBr cond {c} in block {cb} does not dominate block {b}"

/-- Core block/instruction/terminator validation comparing `preIr` against `targetIr`. -/
private def validateIrOptCore (mm : MathMode) (preIr targetIr : IrModule)
    (mapBlk : Array Nat) (mapVal : Array (Option Nat)) (demanded : Array Nat) :
    Except String Unit :=
  if mapBlk.size != targetIr.blocks.size then .error "postToPreBlock size mismatch"
  else if mapVal.size != targetIr.insts.size then .error "postToPreVal size mismatch"
  else do
    let reachPost := computeReachable targetIr
    let vlk := computeOptVlk preIr
    let isPreAnchorArr : Array Bool :=
      mapVal.foldl (fun acc opt =>
        match opt with
        | some id => acc.setIfInBounds id true
        | none => acc) (Array.replicate preIr.insts.size false)
    let isPreAnchor : Nat → Bool := fun id => isPreAnchorArr.getD id false
    let isPreAnchorNonRouterArr : Array Bool :=
      (List.range targetIr.insts.size).foldl (fun acc pIdx =>
        match mapVal[pIdx]?.join, targetIr.insts[pIdx]? with
        | some preId, some pi =>
          if !pi.dead && !isLaneRouter pi.payload then acc.setIfInBounds preId true else acc
        | _, _ => acc) (Array.replicate preIr.insts.size false)
    let isPreAnchorNonRouter : Nat → Bool := fun id => isPreAnchorNonRouterArr.getD id false
    let survivingPostPhiPreArr : Array Bool :=
      (List.range targetIr.blocks.size).foldl (fun acc pb =>
        if !(reachPost.getD pb false) then acc
        else match targetIr.blocks[pb]? with
          | none => acc
          | some postBb =>
            postBb.insts.foldl (fun a pIdx =>
              match targetIr.insts[pIdx]?, mapVal[pIdx]?.join with
              | some pi, some preId =>
                if !pi.dead then
                  match pi.payload with
                  | .phi _ => a.setIfInBounds preId true
                  | _ => a
                else a
              | _, _ => a) acc) (Array.replicate preIr.insts.size false)
    let prePhiCollapseFull := computePrePhiCollapse vlk mm preIr
    let prePhiCollapse : Nat → Option Nat := fun id =>
      if survivingPostPhiPreArr.getD id false then none else prePhiCollapseFull id
    -- Verify every reachable targetIr block against its mapped preIr block.
    for pb in List.range targetIr.blocks.size do
      if !(reachPost.getD pb false) then pure ()
      else
        let preB := mapBlk.getD pb 999999
        match preIr.blocks[preB]?, targetIr.blocks[pb]? with
        | none, _ => throw s!"mapped pre block {preB} out of bounds for post block {pb}"
        | _, none => throw s!"missing post block {pb}"
        | some preBb, some postBb =>
          -- Side-effect parity (StoreScratch / Discard / StoreOutput).
          let preEff := preBb.insts.filterMap fun idx =>
            match preIr.insts[idx]? with
            | some i => if i.dead then none else match i.payload with
              | .storeScratch .. | .discard _ | .storeOutput .. => some idx
              | _ => none
            | none => none
          let postEff := postBb.insts.filterMap fun idx =>
            match targetIr.insts[idx]? with
            | some i => if i.dead then none else match i.payload with
              | .storeScratch .. | .discard _ | .storeOutput .. => some idx
              | _ => none
            | none => none
          if preEff.length != postEff.length then
            throw s!"side-effect count mismatch at post block {pb} (pre {preB})"
          for k in List.range postEff.length do
            let pIdx := postEff.getD k 0
            let rIdx := preEff.getD k 0
            match preIr.insts[rIdx]?, targetIr.insts[pIdx]? with
            | some ri, some pi =>
              let ok := match ri.payload, pi.payload with
                | .storeScratch s1 i1 v1 m1, .storeScratch s2 i2 v2 m2 =>
                  let mMask := if m1 == 0xf then (1 <<< irLanes targetIr v2) - 1 else m1
                  s1 == s2 && m1 == m2 &&
                  checkOptValPairEquiv vlk mm preIr targetIr mapVal prePhiCollapse isPreAnchor
                    isPreAnchorNonRouter 4 i1 i2 1 1 true &&
                  checkOptValPairEquiv vlk mm preIr targetIr mapVal prePhiCollapse isPreAnchor
                    isPreAnchorNonRouter 4 v1 v2 mMask (irLanes targetIr v2) true
                | .discard none, .discard none => true
                | .discard (some c1), .discard (some c2) =>
                  checkOptValPairEquiv vlk mm preIr targetIr mapVal prePhiCollapse isPreAnchor
                    isPreAnchorNonRouter 4 c1 c2 1 1 true
                | .storeOutput o1 v1, .storeOutput o2 v2 =>
                  let l1 := irLanes preIr v1
                  let l2 := irLanes targetIr v2
                  o1 == o2 && l1 == l2 &&
                  checkOptValPairEquiv vlk mm preIr targetIr mapVal prePhiCollapse isPreAnchor
                    isPreAnchorNonRouter 4 v1 v2 ((1 <<< l2) - 1) l2 true
                | _, _ => false
              if !ok then throw s!"side-effect mismatch at post block {pb} index {k}"
            | _, _ => throw s!"missing side-effect instruction at post block {pb}"
          -- Check every surviving pure instruction mapped via `postToPreVal` on its demanded lanes.
          for pIdx in postBb.insts do
            match targetIr.insts[pIdx]? with
            | none => throw s!"missing post inst {pIdx}"
            | some pi =>
              if pi.dead then pure ()
              else
                let dmask := demanded.getD pIdx 0
                if dmask == 0 then pure ()
                else match mapVal[pIdx]?.join with
                  | none => pure () -- synthesized helper (e.g. Pass 2A mul or Pass 2B Ge)
                  | some preId =>
                    match preIr.insts[preId]? with
                    | none => throw s!"postToPreVal[{pIdx}] = {preId} out of bounds"
                    | some ri =>
                      if ri.dead then throw s!"post inst {pIdx} maps to dead pre inst {preId}"
                      if pi.ty != ri.ty then
                        throw s!"type mismatch between post inst {pIdx} and pre inst {preId}"
                      match ri.payload, pi.payload with
                      | .phi preInc, .phi postInc =>
                        if !checkOptPhiEquiv vlk mm preIr targetIr reachPost mapBlk mapVal prePhiCollapse isPreAnchor isPreAnchorNonRouter pb dmask preInc postInc then
                          throw s!"opt phi incoming mismatch at post inst {pIdx} (pre {preId})"
                      | _, _ =>
                        if !checkOptValEquiv vlk mm preIr targetIr mapVal prePhiCollapse isPreAnchor isPreAnchorNonRouter preId pIdx dmask ri pi then
                          throw s!"opt value mismatch on demanded lanes at post inst {pIdx} (pre {preId})"
          -- Terminator correspondence (including Pass 3 dead-branch fold!).
          match preBb.term, postBb.term with
          | .ret, .ret => pure ()
          | .br t1, .br t2 =>
            if mapBlk.getD t2 999999 != t1 then
              throw s!"branch target mismatch at post block {pb}: pre {t1}, mapped {mapBlk.getD t2 999999}"
          | .condBr c1 t1 e1, .condBr c2 t2 e2 =>
            let condOk := checkOptValPairEquiv vlk mm preIr targetIr mapVal prePhiCollapse isPreAnchor
                            isPreAnchorNonRouter 4 c1 c2 1 1 true
            if !condOk || mapBlk.getD t2 999999 != t1 || mapBlk.getD e2 999999 != e1 then
              throw s!"condBr mismatch at post block {pb}"
          | .condBr c1 t1 e1, .br t2 =>
            let m2 := mapBlk.getD t2 999999
            if m2 == t1 && provesConstBoolWith prePhiCollapseFull vlk mm preIr c1 true then pure ()
            else if m2 == e1 && provesConstBoolWith prePhiCollapseFull vlk mm preIr c1 false then pure ()
            else throw s!"unsound dead-branch fold at post block {pb}"
          | _, _ => throw s!"terminator mismatch at post block {pb}"

/-- Top-level `OPT_TRACE_V1` validator. -/
def validateIrOptWithReason (mm : MathMode) (preIr postIr : IrModule) (w : OptWitness) :
    Except String Unit :=
  if preIr.blocks.isEmpty || postIr.blocks.isEmpty then .error "empty ir module in opt trace"
  else if !irDeclsMatch preIr postIr then .error "pre/post ir declarations mismatch"
  else if w.postToPreBlock.getD 0 1 != 0 then .error "post entry block 0 does not map to pre block 0"
  else if !(checkIrSsaWellFormed "pre" preIr).isOk then .error "invalid pre-ir SSA well-formedness"
  else if !(checkIrSsaWellFormed "post" postIr).isOk then .error "invalid post-ir SSA well-formedness"
  else if !checkDomTable preIr w.domPre then .error "invalid pre-ir dominator table"
  else if !checkDemandedClosure postIr w.demandedPost then .error "invalid demandedPost lane closure"
  else
    match w.preSplitIr with
    | none =>
      if !w.splitSteps.isEmpty then .error "splitSteps present without preSplitIr"
      else validateIrOptCore mm preIr postIr w.postToPreBlock w.postToPreVal w.demandedPost
    | some midIr =>
      if w.splitSteps.isEmpty then .error "preSplitIr present without splitSteps"
      else if midIr.blocks.isEmpty then .error "empty preSplitIr module in opt trace"
      else if !irDeclsMatch preIr midIr then .error "pre/mid ir declarations mismatch"
      else if !(checkIrSsaWellFormed "mid" midIr).isOk then .error "invalid mid-ir SSA well-formedness"
      else
        match w.demandedPreSplit with
        | none => .error "missing demandedPreSplit for split opt witness"
        | some demMid =>
          if !checkDemandedClosure midIr demMid then .error "invalid demandedPreSplit lane closure"
          else if !checkSplitCondSteps midIr postIr w.splitSteps then .error "invalid splitCondSteps transformation"
          else validateIrOptCore mm preIr midIr w.postToPreBlock w.postToPreVal demMid

def validateIrOpt (mm : MathMode) (preIr postIr : IrModule) (w : OptWitness) : Bool :=
  match validateIrOptWithReason mm preIr postIr w with
  | .ok () => true
  | .error _ => false

theorem validateIrOpt_ok_iff (mm : MathMode) (preIr postIr : IrModule) (w : OptWitness) :
    validateIrOpt mm preIr postIr w = true ↔ validateIrOptWithReason mm preIr postIr w = .ok () := by
  unfold validateIrOpt
  cases validateIrOptWithReason mm preIr postIr w <;> simp

private theorem if_err_ok_inv {c : Bool} {msg : String} {rest : Except String Unit}
    (h : (if c = true then Except.error msg else rest) = .ok ()) :
    c = false ∧ rest = .ok () := by
  cases c with
  | true => simp at h
  | false => exact ⟨rfl, h⟩

theorem validateIrOpt_checks_hold (mm : MathMode) (preIr postIr : IrModule) (w : OptWitness)
    (h : validateIrOpt mm preIr postIr w = true) :
    irDeclsMatch preIr postIr = true ∧
    (checkIrSsaWellFormed "pre" preIr).isOk = true ∧
    (checkIrSsaWellFormed "post" postIr).isOk = true ∧
    checkDomTable preIr w.domPre = true ∧
    checkDemandedClosure postIr w.demandedPost = true ∧
    w.postToPreBlock.getD 0 1 = 0 ∧
    validateIrOptWithReason mm preIr postIr w = .ok () := by
  have hOk := (validateIrOpt_ok_iff mm preIr postIr w).mp h
  have hRun := hOk
  unfold validateIrOptWithReason at hRun
  have ⟨_, hRun⟩ := if_err_ok_inv hRun
  have ⟨hDecls, hRun⟩ := if_err_ok_inv hRun
  have ⟨hEntry, hRun⟩ := if_err_ok_inv hRun
  have ⟨hPreSsa, hRun⟩ := if_err_ok_inv hRun
  have ⟨hPostSsa, hRun⟩ := if_err_ok_inv hRun
  have ⟨hDom, hRun⟩ := if_err_ok_inv hRun
  have ⟨hDem, _⟩ := if_err_ok_inv hRun
  have hTrue : ∀ b : Bool, (!b) = false → b = true := by intro b hb; cases b <;> simp at hb ⊢
  exact ⟨hTrue _ hDecls, hTrue _ hPreSsa, hTrue _ hPostSsa, hTrue _ hDom, hTrue _ hDem,
         eq_of_bne_false hEntry, hOk⟩

theorem validateIrOpt_postIr_deterministic (O : ExtOracle) (mm : MathMode)
    (postIr : IrModule) (env : RuntimeEnv) (fuel : Nat)
    (obs1 obs2 : FinalObs)
    (h1 : evalIr O mm postIr env fuel = .done obs1)
    (h2 : evalIr O mm postIr env fuel = .done obs2) : obs1 = obs2 :=
  evalIr_deterministic O mm postIr env fuel obs1 obs2 h1 h2

end Dxmt9MslValidator
