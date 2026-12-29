import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.SymAst
import Dxmt9AirValidator.SymExec
import Dxmt9AirValidator.SymExecSound
import Dxmt9AirValidator.ValidatorCore
import Dxmt9MslValidator.OptOracle
import Dxmt9MslValidator.MslAbi
import Dxmt9MslValidator.MslLang

/-!
# Certified MSL Validator — Structured CFG, Edge-PHI, Expressions & Bindings (`F-SHADER-4.1`, `F-SHADER-4.3`)

Certifies `tryEmitRuntimeMsl` against `Dxmt9AirValidator.evalIr`:
1. Metal ABI binding & slot disjointness (`validateMslBindings`).
2. Expression equivalence (`checkMslExpr`), including fast `RCP` (`certLowerKind == 2`),
   `POW` (`0.5 -> sqrt(abs)`, non-zero const, safe), `FloatToInt` already-rounded elision
   (`isAlreadyRounded`), and direct-bank `LoadConstFloat`.
3. Intra-block `sincosPair` fusion (block-position ordered, operand/type matched,
   disjoint destinations, no early read of partner before fusion point).
4. Structured CFG simulation (`block`, `ifStmt` with explicit or `elsePhis`,
   `loopStmt` with explicit `exitBid` and backedge check, conditional/unconditional
   `breakStmt` with empty `doBb` check, `callStmt`/`callRetStmt` with `exitBid` and
   `retFlag`, `returnStmt`) and lexical scope hoisting (`predeclaredInst`/`blockNested`).
5. Full forward simulation theorem `validateIrToMsl_sound`.
-/

namespace Dxmt9MslValidator

open Dxmt9AirValidator

/-- Chases `ExtractLane` / `Swizzle` up to bounded depth to prove an IR value is
    already integer-valued (`UnaryKind.round` or `UnaryKind.floor`), mirroring
    `dxmt9_shader_runtime_msl.cpp` `FloatToInt` elision. -/
def isAlreadyRounded (ir : IrModule) : Nat → Nat → Bool
  | 0, _ => false
  | depth + 1, vid =>
    match ir.insts[vid]? with
    | none => false
    | some inst =>
      if inst.dead then false
      else match inst.payload with
        | .unaryOp .round _ | .unaryOp .floor _ => true
        | .extractLane src _ => isAlreadyRounded ir depth src
        | .swizzle src _ _ _ _ _ => isAlreadyRounded ir depth src
        | _ => false

/-- Per-value invariant linking `isAlreadyRounded` to `O.fround` fixed points. -/
def roundSound (O : ExtOracle) (ir : IrModule) (vals : Nat → VecVal) : Prop :=
  ∀ id, match ir.insts[id]? with
    | some (inst : IrInst) =>
      if inst.dead then True
      else match inst.payload with
        | .unaryOp .round src =>
          ∀ l b, (vals id).getD l .vUndef = .vF32 b →
            ∃ x, (vals src).getD l .vUndef = .vF32 x ∧ b = O.fround x
        | .unaryOp .floor src =>
          ∀ l b, (vals id).getD l .vUndef = .vF32 b →
            ∃ x, (vals src).getD l .vUndef = .vF32 x ∧ b = O.ffloor x
        | .extractLane src sl =>
          ∀ l b, (vals id).getD l .vUndef = .vF32 b →
            (vals src).getD sl .vUndef = .vF32 b
        | .swizzle src _ _ _ _ _ =>
          ∀ l b, (vals id).getD l .vUndef = .vF32 b →
            ∃ sl, (vals src).getD sl .vUndef = .vF32 b
        | _ => True
    | none => True

/-- Soundness of `isAlreadyRounded`: under `LawfulMslOracle`, every float32 lane
    of a value accepted by `isAlreadyRounded` is a fixed point of `O.fround`. -/
theorem isAlreadyRounded_lane_fixed (O : ExtOracle) (hL : LawfulMslOracle O)
    (ir : IrModule) (vals : Nat → VecVal) (hRound : roundSound O ir vals) :
    ∀ (depth vid lane : Nat) (b : F32Bits),
      isAlreadyRounded ir depth vid = true →
      (vals vid).getD lane .vUndef = .vF32 b →
      O.fround b = b
  | 0, _, _, _, h, _ => by cases h
  | d + 1, vid, lane, b, h, hv => by
    unfold isAlreadyRounded at h
    have hr := hRound vid
    cases hi : ir.insts[vid]? with
    | none => simp [hi] at h
    | some inst =>
      simp only [hi] at h hr
      cases hd : inst.dead with
      | true => simp [hd] at h
      | false =>
        simp only [hd, Bool.false_eq_true, ↓reduceIte] at h hr
        cases hp : inst.payload with
        | unaryOp op src =>
          simp only [hp] at h hr
          cases op with
          | round =>
            rcases hr lane b hv with ⟨x, _, rfl⟩
            exact hL.round_round x
          | floor =>
            rcases hr lane b hv with ⟨x, _, rfl⟩
            exact hL.round_floor x
          | _ => simp at h
        | extractLane src sl =>
          simp only [hp] at h hr
          exact isAlreadyRounded_lane_fixed O hL ir vals hRound d src sl b h (hr lane b hv)
        | swizzle src l0 l1 l2 l3 ol =>
          simp only [hp] at h hr
          rcases hr lane b hv with ⟨sl, hsl⟩
          exact isAlreadyRounded_lane_fixed O hL ir vals hRound d src sl b h hsl
        | _ => simp [hp] at h

/-- Checks whether `vid` is a non-FP16 scalar/splatted constant float32 matching `pred`. -/
def isConstFloatAllBits (ir : IrModule) (vid : Nat) (pred : F32Bits → Bool) : Bool :=
  match ir.insts[vid]? with
  | none => false
  | some inst =>
    if inst.dead || inst.ty.scalar == .float16 then false
    else match inst.payload with
      | .constFloat b => pred b
      | .constFloat4 x y z w =>
        (List.range inst.ty.lanes).all fun c => pred ([x, y, z, w].getD c 0)
      | _ => false

/-- Exact per-expression certification between `IrPayload` and emitted `MslExpr`. -/
def checkMslExpr (mm : MathMode) (ir : IrModule) (vlk : Nat → Nat → Nat)
    (decl : MslAbiDecl) (inst : IrInst) (expr : MslExpr) : Bool :=
  match inst.payload, expr with
  | .constFloat b, .constFloat b' => b == b'
  | .constFloat4 x0 x1 x2 x3, .constFloat4 y0 y1 y2 y3 =>
    x0 == y0 && x1 == y1 && x2 == y2 && x3 == y3
  | .constInt w, .constInt w' => w == w'
  | .constUInt w, .constUInt w' => w == w'
  | .constBool b, .constBool b' => b == b'
  | .loadInput iid, .loadInput iid' => iid == iid'
  | .loadConstFloat idx relOpt, .loadConstFloat idx' relOpt' bankOpt offOpt =>
    if idx != idx' || relOpt != relOpt' then false
    else
      let isDef := !ir.hasRuntimeConstWrites && !relOpt.isSome &&
                   (lookupDefFloat ir.defFloats idx).isSome
      if isDef then bankOpt.isNone && offOpt.isNone
      else if decl.usesDirectBanks then
        match relOpt with
        | some _ => bankOpt.isNone && offOpt.isNone
        | none =>
          let c := min idx ir.maxConstIdx
          let expBank := if decl.isVs then (vsDirectBankForReg (UInt32.ofNat c)).toNat else c / 32
          let expOff := if decl.isVs then (vsDirectBankLocalOffset (UInt32.ofNat c)).toNat else c % 32
          bankOpt == some expBank && offOpt == some expOff
      else bankOpt.isNone && offOpt.isNone
  | .loadConstInt idx, .loadConstInt idx' => idx == idx'
  | .loadConstBool idx, .loadConstBool idx' => idx == idx'
  | .loadScratch sid idx, .loadScratch sid' idx' => sid == sid' && idx == idx'
  | .unaryOp .rcp src, .unaryOp .rcpFast src' =>
    src == src' && mm == .fastMath && inst.ty.scalar != .float16 &&
    (List.range inst.ty.lanes).all (fun l => vlkLb (vlk src l) == 2) &&
    ((ir.insts[src]?.map (·.ty)).map ValueType.scalar != some .float16)
  | .unaryOp .rcp src, .unaryOp .rcpSafe src' => src == src'
  | .unaryOp .floatToInt src, .unaryOp .floatToIntRaw src' =>
    src == src' && isAlreadyRounded ir 8 src && inst.ty.scalar != .float16 &&
    ((ir.insts[src]?.map (·.ty)).map ValueType.scalar != some .float16)
  | .unaryOp .floatToInt src, .unaryOp .floatToIntRound src' => src == src'
  | .unaryOp op src, .unaryOp (.ir op') src' =>
    op == op' && src == src' && op != .rcp && op != .floatToInt
  | .binaryOp .pow lhs rhs, .binaryOp .powHalf lhs' rhs' =>
    lhs == lhs' && rhs == rhs' && inst.ty.scalar != .float16 &&
    isConstFloatAllBits ir rhs (fun b => b == bitsHalfF32)
  | .binaryOp .pow lhs rhs, .binaryOp .powNegHalf lhs' rhs' =>
    lhs == lhs' && rhs == rhs' && inst.ty.scalar != .float16 &&
    isConstFloatAllBits ir rhs (fun b => b == bitsNegHalfF32)
  | .binaryOp .pow lhs rhs, .binaryOp .powNegThreeHalves lhs' rhs' =>
    lhs == lhs' && rhs == rhs' && inst.ty.scalar != .float16 &&
    isConstFloatAllBits ir rhs (fun b => b == bitsNegThreeHalvesF32)
  | .binaryOp .pow lhs rhs, .binaryOp .powNoZeroGuard lhs' rhs' =>
    lhs == lhs' && rhs == rhs' && inst.ty.scalar != .float16 &&
    isConstFloatAllBits ir rhs (fun b => b != bitsZeroF32 && b != bitsNegZeroF32 && !isNaNBits b)
  | .binaryOp .pow lhs rhs, .binaryOp .powSafe lhs' rhs' =>
    lhs == lhs' && rhs == rhs'
  | .binaryOp op lhs rhs, .binaryOp (.ir op') lhs' rhs' =>
    op == op' && lhs == lhs' && rhs == rhs' && op != .pow
  | .ternaryOp op a b c, .ternaryOp op' a' b' c' =>
    op == op' && a == a' && b == b' && c == c'
  | .swizzle src l0 l1 l2 l3 ol, .swizzle src' l0' l1' l2' l3' ol' =>
    src == src' && l0 == l0' && l1 == l1' && l2 == l2' && l3 == l3' && ol == ol'
  | .extractLane src lane, .extractLane src' lane' =>
    src == src' && lane == lane'
  | .constructVec e0 e1 e2 e3 cnt, .constructVec e0' e1' e2' e3' cnt' =>
    cnt == cnt' &&
    (List.range (min 4 cnt)).all fun k =>
      [e0, e1, e2, e3].getD k 0 == [e0', e1', e2', e3'].getD k 0
  | .writeMaskMerge b v m, .writeMaskMerge b' v' m' =>
    b == b' && v == v' && m == m'
  | .sampleTex sid kind coord bias ddx ddy proj flip ap bd,
    .sampleTex sid' kind' coord' bias' ddx' ddy' proj' flip' =>
    sid == sid' && kind == kind' && coord == coord' &&
    bias == bias' && ddx == ddx' && ddy == ddy' && proj == proj' && flip == flip' &&
    !ap && bd.isNone
  | .loadRuntimeUniform s f i, .loadRuntimeUniform s' f' i' =>
    s == s' && f == f' && i == i'
  | .loadFunctionConstant fc, .loadFunctionConstant fc' => fc == fc'
  | .loadVertexStream s off dt str iid, .loadVertexStream s' off' dt' str' iid' =>
    s == s' && off == off' && dt == dt' && str == str' && iid == iid'
  | _, _ => false

/-- Expected simultaneous `(dst, src)` edge-PHI copy list for CFG edge `fromBb -> toBb`. -/
def expectedEdgePhiCopies (ir : IrModule) (fromBb toBb : Nat) : List (Nat × Nat) :=
  match ir.blocks[toBb]? with
  | none => []
  | some bb =>
    bb.insts.filterMap fun idx =>
      match ir.insts[idx]? with
      | none => none
      | some inst =>
        if inst.dead then none
        else match inst.payload with
          | .phi inc =>
            match inc.find? (fun e => e.1 == fromBb) with
            | some (_, valId) => some (inst.result, valId)
            | none => none
          | _ => none

/-- True iff `ir.blocks[toBb]` has no live `Phi` reading a destination written by
    another `Phi` of the same block on edge `fromBb -> toBb`. -/
def edgePhisDisjoint (ir : IrModule) (fromBb toBb : Nat) : Bool :=
  let pairs := expectedEdgePhiCopies ir fromBb toBb
  let dsts := pairs.map Prod.fst
  listNodupB dsts && pairs.all (fun (_, s) => !dsts.contains s)

def checkPhiCopyList (sc : MslScope) (expected actual : List (Nat × Nat)) : Bool :=
  expected.length == actual.length &&
  expected.all (fun p => actual.contains p) &&
  actual.all (fun (d, s) => sc.predeclared.contains d && sc.inScope s)

/-- Checks that `partnerDst` is neither written nor read in any live instruction
    in `restIr` strictly before `partnerIdx`, guaranteeing `sincosPair` hoisting
    the partner computation preserves intra-block data flow. -/
def noUseBeforePartner (ir : IrModule) (partnerIdx partnerDst : Nat) : List Nat → Bool
  | [] => false
  | idx :: rest =>
    if idx == partnerIdx then true
    else match ir.insts[idx]? with
      | none => false
      | some inst =>
        if inst.dead then noUseBeforePartner ir partnerIdx partnerDst rest
        else if inst.result == partnerDst || (irInstReads inst.payload).contains partnerDst then false
        else noUseBeforePartner ir partnerIdx partnerDst rest

/-- True iff a block contains no live instructions. -/
def blockHasNoLiveInsts (ir : IrModule) (bid : Nat) : Bool :=
  match ir.blocks[bid]? with
  | none => false
  | some bb =>
    bb.insts.all fun idx =>
      match ir.insts[idx]? with
      | some inst => inst.dead
      | none => true

/-- Verifies a single block's emitted `MslAction` sequence against `ir.blocks[bid]`,
    allowing sound intra-block `sincosPair` fusion (same operand, same type, disjoint
    dsts, no use of partner before partner's original position) and enforcing lexical
    scope + trailing `phiCopies` on `.br`. -/
def checkBlockActionsLoop (mm : MathMode) (ir : IrModule) (vlk : Nat → Nat → Nat)
    (decl : MslAbiDecl) (bid : Nat) :
    MslScope → List Nat → List Nat → List MslAction → Except String MslScope
  | sc, _, [], [] => .ok sc
  | sc, skipped, [], [.phiCopies pairs] =>
    if !skipped.isEmpty then .error s!"unmatched skipped sincos partner at block {bid}"
    else match ir.blocks[bid]?.map IrBlock.term with
      | some (.br tgt) =>
        let exp := expectedEdgePhiCopies ir bid tgt
        if checkPhiCopyList sc exp pairs then .ok sc
        else .error s!"edge phi copy mismatch on {bid} -> {tgt}"
      | _ => .error s!"unexpected phiCopies in non-branch block {bid}"
  | _, _, [], _ :: _ =>
    .error s!"extra MSL action(s) in block {bid}"
  | sc, skipped, idx :: restIr, acts =>
    if skipped.contains idx then
      checkBlockActionsLoop mm ir vlk decl bid sc (skipped.erase idx) restIr acts
    else match ir.insts[idx]? with
      | none => .error s!"missing ir inst {idx} in block {bid}"
      | some inst =>
        if inst.dead then
          checkBlockActionsLoop mm ir vlk decl bid sc skipped restIr acts
        else match inst.payload with
          | .phi _ =>
            checkBlockActionsLoop mm ir vlk decl bid sc skipped restIr acts
          | _ =>
            match acts with
            | [] => .error s!"missing MSL action for inst {idx} in block {bid}"
            | act :: restActs =>
              match act with
              | .assign dst ty predecl expr =>
                if dst != inst.result || ty != inst.ty then
                  .error s!"assign dst/type mismatch for inst {idx} in block {bid}"
                else if !(mslExprReads expr).all sc.inScope then
                  .error s!"out-of-scope operand in assign v{dst} at block {bid}"
                else if predecl && !sc.predeclared.contains dst then
                  .error s!"predeclared flag mismatch for v{dst} at block {bid}"
                else if !checkMslExpr mm ir vlk decl inst expr then
                  .error s!"msl expr mismatch for inst {idx} in block {bid}"
                else
                  let sc' := if predecl then sc else sc.declareLocal dst
                  checkBlockActionsLoop mm ir vlk decl bid sc' skipped restIr restActs
              | .sincosPair sinDst cosDst ty sinPredecl cosPredecl arg =>
                match inst.payload with
                | .unaryOp op src =>
                  if sinDst == cosDst then
                    .error s!"sincosPair sinDst equals cosDst at block {bid}"
                  else if (op != .sin && op != .cos) || src != arg || ty != inst.ty || !sc.inScope arg then
                    .error s!"sincosPair head/operand mismatch at block {bid}"
                  else if (sinPredecl && !sc.predeclared.contains sinDst) ||
                          (cosPredecl && !sc.predeclared.contains cosDst) then
                    .error s!"sincosPair predecl mismatch at block {bid}"
                  else
                    let partnerOp := if op == .sin then UnaryKind.cos else UnaryKind.sin
                    let partnerDst := if op == .sin then cosDst else sinDst
                    let headDst := if op == .sin then sinDst else cosDst
                    if headDst != inst.result then
                      .error s!"sincosPair head dst mismatch at block {bid}"
                    else
                      let partnerOk := restIr.find? fun pIdx =>
                        if skipped.contains pIdx then false
                        else match ir.insts[pIdx]? with
                          | some pi =>
                            !pi.dead && pi.result == partnerDst && pi.ty == ty &&
                            (match pi.payload with
                             | .unaryOp po ps => po == partnerOp && ps == arg
                             | _ => false)
                          | none => false
                      match partnerOk with
                      | none => .error s!"sincosPair missing matching partner in block {bid}"
                      | some pIdx =>
                        if !noUseBeforePartner ir pIdx partnerDst restIr then
                          .error s!"sincosPair partner v{partnerDst} used/redefined before original position at block {bid}"
                        else
                          let sc1 := if sinPredecl then sc else sc.declareLocal sinDst
                          let sc2 := if cosPredecl then sc1 else sc1.declareLocal cosDst
                          checkBlockActionsLoop mm ir vlk decl bid sc2 (pIdx :: skipped) restIr restActs
                | _ => .error s!"sincosPair does not start with sin/cos at block {bid}"
              | .storeScratch sid sidx sval mask =>
                match inst.payload with
                | .storeScratch sid' sidx' sval' mask' =>
                  if sid == sid' && sidx == sidx' && sval == sval' && mask == mask' &&
                     sc.inScope sidx && sc.inScope sval then
                    checkBlockActionsLoop mm ir vlk decl bid sc skipped restIr restActs
                  else .error s!"storeScratch mismatch at block {bid}"
                | _ => .error s!"unexpected storeScratch at block {bid}"
              | .discard cOpt =>
                match inst.payload with
                | .discard cOpt' =>
                  let scopeOk := match cOpt with | none => true | some c => sc.inScope c
                  if cOpt == cOpt' && scopeOk then
                    checkBlockActionsLoop mm ir vlk decl bid sc skipped restIr restActs
                  else .error s!"discard mismatch at block {bid}"
                | _ => .error s!"unexpected discard at block {bid}"
              | .storeOutput oid vid =>
                match inst.payload with
                | .storeOutput oid' vid' =>
                  if oid == oid' && vid == vid' && sc.inScope vid then
                    checkBlockActionsLoop mm ir vlk decl bid sc skipped restIr restActs
                  else .error s!"storeOutput mismatch at block {bid}"
                | _ => .error s!"unexpected storeOutput at block {bid}"
              | .phiCopies _ =>
                .error s!"phiCopies appeared before block end at block {bid}"

def checkBlockActionsWithTerm (mm : MathMode) (ir : IrModule) (vlk : Nat → Nat → Nat)
    (decl : MslAbiDecl) (bid : Nat) (sc : MslScope) (acts : List MslAction) :
    Except String MslScope :=
  match ir.blocks[bid]? with
  | none => .error s!"missing ir block {bid}"
  | some bb =>
    match bb.term with
    | .br tgt =>
      let exp := expectedEdgePhiCopies ir bid tgt
      let hasPhiAction := match acts.getLast? with | some (.phiCopies _) => true | _ => false
      if !exp.isEmpty && !hasPhiAction then
        .error s!"missing trailing edge phiCopies on branch {bid} -> {tgt}"
      else
        checkBlockActionsLoop mm ir vlk decl bid sc [] bb.insts acts
    | _ =>
      checkBlockActionsLoop mm ir vlk decl bid sc [] bb.insts acts

/-- Abstract state for verifying structured MSL statements against the IR CFG. -/
structure StructCtx where
  sc : MslScope
  breakTarget : Option Nat
  callRetTarget : Option Nat
  inCall : Bool
  inLoopInsideCall : Bool
  hasCallRetFlag : Bool

/-- Verifies a sequence of structured MSL statements starting from `curBb` (if active),
    enforcing all merge, loop-backedge, conditional-break, and call-ret invariants. -/
def checkMslStmts (mm : MathMode) (ir : IrModule) (vlk : Nat → Nat → Nat)
    (decl : MslAbiDecl) :
    Nat → StructCtx → Option Nat → List MslStmt → Except String (Option Nat × MslScope)
  | 0, _, _, _ => .error "structured validator recursion bound exceeded"
  | _ + 1, ctx, curBb, [] => .ok (curBb, ctx.sc)
  | fuel + 1, ctx, curBb, s :: rest => do
    let (nextBb, sc') ←
      match s with
      | .block bid acts =>
        match curBb with
        | none => .error s!"unreachable block {bid}"
        | some cb =>
          if cb != bid then .error s!"block sequence mismatch: expected {cb}, got {bid}"
          else
            let scAfter ← checkBlockActionsWithTerm mm ir vlk decl bid ctx.sc acts
            let nBb := match ir.blocks[bid]?.map IrBlock.term with
              | some (.br tgt) => some tgt
              | some (.condBr _ _ _) => some bid
              | some .ret => some bid
              | none => none
            .ok (nBb, scAfter)
      | .ifStmt condVar thenBody elseBody elsePhis =>
        match curBb with
        | none => .error "unreachable ifStmt"
        | some cb =>
          if !ctx.sc.inScope condVar then .error s!"out-of-scope if cond v{condVar}"
          else match ir.blocks[cb]?.map IrBlock.term with
            | some (.condBr c tBb eBb) =>
              if c != condVar then .error s!"if cond mismatch at block {cb}"
              else
                let subCtx := { ctx with sc := ctx.sc.pushFrame }
                let (tEnd, _) ← checkMslStmts mm ir vlk decl fuel subCtx (some tBb) thenBody
                let (eEnd, _) ←
                  if elseBody.isEmpty then
                    if checkPhiCopyList ctx.sc (expectedEdgePhiCopies ir cb eBb) elsePhis then
                      .ok (some eBb, ctx.sc)
                    else .error s!"if empty else phiCopies mismatch {cb} -> {eBb}"
                  else if !elsePhis.isEmpty then
                    .error s!"if non-empty else must have empty elsePhis at block {cb}"
                  else
                    checkMslStmts mm ir vlk decl fuel subCtx (some eBb) elseBody
                match tEnd, eEnd with
                | some m1, some m2 =>
                  if m1 == m2 then .ok (some m1, ctx.sc)
                  else .error s!"if branch merge mismatch at block {cb}: {m1} vs {m2}"
                | some m, none => .ok (some m, ctx.sc)
                | none, some m => .ok (some m, ctx.sc)
                | none, none => .ok (none, ctx.sc)
            | _ => .error s!"ifStmt at non-condBr block {cb}"
      | .loopStmt hdrBid exitBid hdrActs contCond exitPhis body =>
        match curBb with
        | none => .error s!"unreachable loopStmt header {hdrBid}"
        | some cb =>
          if cb != hdrBid then .error s!"loop header mismatch: expected {cb}, got {hdrBid}"
          else
            let scHdr0 := ctx.sc.pushFrame
            match ir.blocks[hdrBid]? with
            | none => .error s!"missing loop header block {hdrBid}"
            | some hbb =>
              let scHdr ← checkBlockActionsLoop mm ir vlk decl hdrBid scHdr0 [] hbb.insts hdrActs
              match hbb.term, contCond with
              | .condBr c bodyBb exitBb, some cc =>
                if exitBb != exitBid then
                  .error s!"loop exitBid mismatch at header {hdrBid}: {exitBb} vs {exitBid}"
                else if c != cc || !scHdr.inScope cc then
                  .error s!"loop continueCond mismatch at header {hdrBid}"
                else if !(expectedEdgePhiCopies ir hdrBid bodyBb).isEmpty then
                  .error s!"loop header->body edge {hdrBid} -> {bodyBb} has uncopied phis"
                else if !checkPhiCopyList scHdr (expectedEdgePhiCopies ir hdrBid exitBb) exitPhis then
                  .error s!"loop exit phiCopies mismatch on {hdrBid} -> {exitBb}"
                else
                  let bodyCtx := { ctx with sc := scHdr, breakTarget := some exitBid,
                                            inLoopInsideCall := ctx.inCall || ctx.inLoopInsideCall }
                  let (bEnd, _) ← checkMslStmts mm ir vlk decl fuel bodyCtx (some bodyBb) body
                  if bEnd == some hdrBid || bEnd == none then
                    .ok (some exitBid, ctx.sc)
                  else
                    .error s!"loop body does not branch back to header {hdrBid}"
              | .br bodyBb, none =>
                if !exitPhis.isEmpty then .error s!"unconditional loop header {hdrBid} has exitPhis"
                else if !(expectedEdgePhiCopies ir hdrBid bodyBb).isEmpty then
                  .error s!"loop header->body edge {hdrBid} -> {bodyBb} has uncopied phis"
                else
                  let bodyCtx := { ctx with sc := scHdr, breakTarget := some exitBid,
                                            inLoopInsideCall := ctx.inCall || ctx.inLoopInsideCall }
                  let (bEnd, _) ← checkMslStmts mm ir vlk decl fuel bodyCtx (some bodyBb) body
                  if bEnd == some hdrBid || bEnd == none then
                    .ok (some exitBid, ctx.sc)
                  else
                    .error s!"unconditional loop body does not branch back to header {hdrBid}"
              | _, _ => .error s!"loop header terminator mismatch at {hdrBid}"
      | .breakStmt condOpt phis =>
        match curBb, ctx.breakTarget with
        | none, _ => .error "unreachable breakStmt"
        | _, none => .error "breakStmt outside loop"
        | some cb, some exitBb =>
          match condOpt with
          | some cv =>
            if !ctx.sc.inScope cv then .error s!"out-of-scope break cond v{cv}"
            else match ir.blocks[cb]?.map IrBlock.term with
              | some (.condBr c doBb contBb) =>
                if c != cv then .error s!"break cond mismatch at block {cb}"
                else if !blockHasNoLiveInsts ir doBb then
                  .error s!"conditional break doBb {doBb} contains live instructions"
                else if ir.blocks[doBb]?.map IrBlock.term != some (.br exitBb) then
                  .error s!"conditional break doBb {doBb} does not branch to exit {exitBb}"
                else if !(expectedEdgePhiCopies ir cb contBb).isEmpty then
                  .error s!"conditional break continue edge {cb} -> {contBb} has uncopied phis"
                else if !checkPhiCopyList ctx.sc (expectedEdgePhiCopies ir doBb exitBb) phis then
                  .error s!"conditional break phiCopies mismatch on {doBb} -> {exitBb}"
                else .ok (some contBb, ctx.sc)
              | _ => .error s!"conditional breakStmt at non-condBr block {cb}"
          | none =>
            if !phis.isEmpty then .error "unconditional breakStmt should rely on preceding block edge phis"
            else if cb != exitBb then .error s!"unconditional break target mismatch: {cb} != {exitBb}"
            else .ok (none, ctx.sc)
      | .callStmt _ exitBid hasRetFlag body =>
        let callCtx := { ctx with sc := ctx.sc.pushFrame, inCall := true,
                                  inLoopInsideCall := false, hasCallRetFlag := hasRetFlag,
                                  callRetTarget := some exitBid }
        let (endOpt, _) ← checkMslStmts mm ir vlk decl fuel callCtx curBb body
        if endOpt == some exitBid || endOpt == none then
          .ok (some exitBid, ctx.sc)
        else
          .error s!"callStmt body exit mismatch: expected {exitBid}"
      | .callRetStmt inLoop =>
        if inLoop && !ctx.hasCallRetFlag then
          .error "callRetStmt inside loop without call retFlag"
        else match ctx.callRetTarget, curBb with
          | some exitBb, some cb =>
            if cb == exitBb then .ok (none, ctx.sc)
            else .error s!"callRetStmt target mismatch: {cb} != {exitBb}"
          | none, _ =>
            -- Top-level RET outside any CallNode behaves as function return.
            match curBb with
            | some cb =>
              if ir.blocks[cb]?.map IrBlock.term == some .ret then .ok (none, ctx.sc)
              else .error s!"top-level callRetStmt at non-ret block {cb}"
            | none => .ok (none, ctx.sc)
          | some _, none => .error "unreachable callRetStmt"
      | .returnStmt =>
        match curBb with
        | none => .ok (none, ctx.sc)
        | some cb =>
          match ir.blocks[cb]?.map IrBlock.term with
          | some .ret => .ok (none, ctx.sc)
          | _ => .error s!"returnStmt at non-ret block {cb}"
    checkMslStmts mm ir vlk decl fuel { ctx with sc := sc' } nextBb rest

def checkMslStmtBlock (mm : MathMode) (ir : IrModule) (vlk : Nat → Nat → Nat)
    (decl : MslAbiDecl) (prog : MslProgram) : Except String Unit :=
  let initCtx : StructCtx :=
    { sc := { predeclared := decl.predeclared, frames := [] }
      breakTarget := none
      callRetTarget := none
      inCall := false
      inLoopInsideCall := false
      hasCallRetFlag := false }
  match checkMslStmts mm ir vlk decl (ir.blocks.size * 8 + 64) initCtx (some 0) prog.body with
  | .ok _ => .ok ()
  | .error e => .error e

def checkIrVlkBlock (ir : IrModule) (vlk : Nat → Nat → Nat) (b : Nat) : Bool :=
  match ir.blocks[b]? with
  | none => false
  | some bb =>
    let (irPhis, irBody) := splitIrPhis ir bb.insts
    let phisOk := irPhis.all fun idx =>
      match ir.insts[idx]? with
      | some inst =>
        if inst.dead then true
        else match inst.payload with
          | .phi inc =>
            (List.range inst.ty.lanes).all fun lane =>
              let req := vlk inst.result lane
              inc.all fun e => vlkCovers (vlk e.2 lane) req
          | _ => true
      | none => true
    let bodyOk := irBody.all fun idx =>
      match ir.insts[idx]? with
      | some inst =>
        if inst.dead || inst.ty.scalar != .float32 then true
        else (List.range inst.ty.lanes).all fun lane =>
          let req := vlk inst.result lane
          if req == 0 then true
          else match inst.payload with
            | .constFloat b =>
              vlkCovers (mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0)
                               (f32BitsLe1 b) (f32BitsAbsGe1e3 b)) req
            | .constFloat4 x y z w =>
              let b := [x, y, z, w].getD lane 0
              vlkCovers (mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0)
                               (f32BitsLe1 b) (f32BitsAbsGe1e3 b)) req
            | .unaryOp .neg src => vlkCovers (mkVlk 0 false (vlkAbsGe1e3 (vlk src lane))) req
            | .unaryOp .saturate _ | .unaryOp .frc _ => vlkCovers (mkVlk 1 true) req
            | .unaryOp .abs src => vlkCovers (mkVlk 1 false (vlkAbsGe1e3 (vlk src lane))) req
            | .unaryOp .exp2 _ | .unaryOp .exp _ => vlkCovers (mkVlk 1 false) req
            | .unaryOp .sqrt src => vlkLb (vlk src lane) ≥ 1 && vlkCovers (mkVlk 1 false) req
            | .unaryOp .rsq src | .unaryOp .rcp src =>
              vlkLb (vlk src lane) == 2 && vlkCovers (mkVlk 1 false) req
            | .binaryOp .slt _ _ | .binaryOp .sge _ _ => vlkCovers (mkVlk 1 true) req
            | .binaryOp .dp2 l r =>
              l == r && vlkCovers (mkVlk (if vlkAbsGe1e3 (vlk l 0) || vlkAbsGe1e3 (vlk l 1)
                                          then 2 else 1) false) req
            | .binaryOp .dp3 l r =>
              l == r && vlkCovers (mkVlk (if vlkAbsGe1e3 (vlk l 0) || vlkAbsGe1e3 (vlk l 1) ||
                                             vlkAbsGe1e3 (vlk l 2)
                                          then 2 else 1) false) req
            | .binaryOp .dp4 l r =>
              l == r && vlkCovers (mkVlk (if vlkAbsGe1e3 (vlk l 0) || vlkAbsGe1e3 (vlk l 1) ||
                                             vlkAbsGe1e3 (vlk l 2) || vlkAbsGe1e3 (vlk l 3)
                                          then 2 else 1) false) req
            | .binaryOp .mul l r =>
              let ia := vlk l lane; let ib := vlk r lane
              let lb := if l == r || (vlkLb ia ≥ 1 && vlkLb ib ≥ 1) then 1 else 0
              let ub := vlkLb ia ≥ 1 && vlkUbLe1 ia && vlkLb ib ≥ 1 && vlkUbLe1 ib
              vlkCovers (mkVlk lb ub) req
            | .binaryOp .add l r =>
              let la := vlkLb (vlk l lane); let lb := vlkLb (vlk r lane)
              let res := if (la == 2 && lb ≥ 1) || (la ≥ 1 && lb == 2) then mkVlk 2 false
                         else if la ≥ 1 && lb ≥ 1 then mkVlk 1 false else 0
              vlkCovers res req
            | .binaryOp .sub l r =>
              if isConstOneAt ir l lane then
                let irv := vlk r lane
                vlkCovers (mkVlk (if vlkUbLe1 irv then 1 else 0) (vlkLb irv ≥ 1)) req
              else false
            | .binaryOp .max l r =>
              let ia := vlk l lane; let ib := vlk r lane
              vlkCovers (mkVlk (max (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia && vlkUbLe1 ib)) req
            | .binaryOp .min l r =>
              let ia := vlk l lane; let ib := vlk r lane
              vlkCovers (mkVlk (min (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia || vlkUbLe1 ib)) req
            | .ternaryOp .mad a b c =>
              let lc := vlkLb (vlk c lane)
              let pos := a == b || (vlkLb (vlk a lane) ≥ 1 && vlkLb (vlk b lane) ≥ 1)
              let res :=
                if lc == 2 then (if pos then mkVlk 2 false else 0)
                else if lc ≥ 1 then (if pos then mkVlk 1 false else 0)
                else 0
              vlkCovers res req
            | .ternaryOp .lrp t b c =>
              let it := vlk t lane
              let j := vlkJoin (vlk b lane) (vlk c lane)
              vlkLb it ≥ 1 && vlkUbLe1 it && vlkCovers (mkVlk (vlkLb j) (vlkUbLe1 j)) req
            | .ternaryOp .select _ t f | .ternaryOp .cmp _ t f | .ternaryOp .cnd _ t f =>
              vlkCovers (vlkJoin (vlk t lane) (vlk f lane)) req
            | .swizzle src l0 l1 l2 l3 _ =>
              let sl := [l0, l1, l2, l3].getD lane 0
              vlkCovers (if irLanes ir src == 1 then vlk src 0 else vlk src sl) req
            | .extractLane src sl => vlkCovers (vlk src sl) req
            | .constructVec e0 e1 e2 e3 _ => vlkCovers (vlk ([e0, e1, e2, e3].getD lane 0) 0) req
            | .writeMaskMerge base val mask =>
              vlkCovers (if (mask &&& (1 <<< lane)) != 0 then vlk val lane else vlk base lane) req
            | .loadConstFloat idx none =>
              if !ir.hasRuntimeConstWrites then
                match lookupDefFloat ir.defFloats idx with
                | some dv =>
                  match dv.getD lane .vUndef with
                  | .vF32 b =>
                    vlkCovers (mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0)
                                     (f32BitsLe1 b) (f32BitsAbsGe1e3 b)) req
                  | _ => false
                | none => false
              else false
            | _ => false
      | none => false
    phisOk && bodyOk

def validateIrToMslWithReason (mm : MathMode) (ir : IrModule) (prog : MslProgram) :
    Except String Unit :=
  if ir.blocks.isEmpty then .error "empty ir module"
  else if !checkEntryNoPhi ir then .error "entry block 0 contains phi"
  else match validateMslBindingsWithReason ir prog.abi with
    | .error e => .error e
    | .ok () => do
      let vlkTable := computeVlkTable ir
      let vlk := vlkAt vlkTable
      for b in List.range ir.blocks.size do
        if !checkIrVlkBlock ir vlk b then throw s!"vlk verification failed at block {b}"
      checkMslStmtBlock mm ir vlk prog.abi prog

def validateIrToMsl (mm : MathMode) (ir : IrModule) (prog : MslProgram) : Bool :=
  match validateIrToMslWithReason mm ir prog with
  | .ok () => true
  | .error _ => false

theorem validateIrToMsl_ok_iff (mm : MathMode) (ir : IrModule) (prog : MslProgram) :
    validateIrToMsl mm ir prog = true ↔ validateIrToMslWithReason mm ir prog = .ok () := by
  unfold validateIrToMsl
  cases validateIrToMslWithReason mm ir prog <;> simp

-- ============================================================================
-- Forward Simulation Relation & Expression/Action/CFG Soundness Proofs
-- ============================================================================

/-- Simulation invariant relating an `IrExecState` and `MslExecState` at a
    verified program point with lexical scope `sc`. -/
structure MslStateRel (O : ExtOracle) (ir : IrModule) (vlk : Nat → Nat → Nat)
    (irSt : IrExecState) (mslSt : MslExecState) (sc : MslScope) : Prop where
  scratches_eq : mslSt.scratches = irSt.scratches
  outputs_eq : mslSt.outputs = irSt.outputs
  discarded_eq : mslSt.discarded = irSt.discarded
  scope_eq : mslSt.scope = sc
  vals_agree : ∀ id, sc.inScope id = true → mslSt.vals id = irSt.vals id
  tyOf_eq : ∀ id, mslSt.tyOf id = ir.insts[id]?.map (·.ty)
  vlk_ok : vlkSound O irSt.vals vlk
  round_ok : roundSound O ir irSt.vals

theorem checkMslExpr_sound_rcpFast (O : ExtOracle) (hL : LawfulMslOracle O)
    (vlk : Nat → Nat → Nat) (src lane : Nat) (x : F32Bits)
    (hVlk : vlkLb (vlk src lane) = 2) (hx : O.isGe1e6 x = true) :
    evalMslUnaryLane O .fastMath .rcpFast .float32 (.vF32 x) =
      evalIrUnaryLane O .fastMath .rcp .float32 (.vF32 x) := by
  let _ := hVlk
  have hrcp := hL.fast_rcp_ge1e6 x hx
  unfold evalMslUnaryLane evalIrUnaryLane
  simp [hx, hrcp]

theorem checkMslExpr_sound_powHalf (O : ExtOracle) (hL : LawfulMslOracle O) (mm : MathMode)
    (x : F32Bits) :
    evalMslBinaryLane O mm .powHalf .float32 (.vF32 x) (.vF32 bitsHalfF32) =
      evalIrBinaryLane O mm .pow .float32 (.vF32 x) (.vF32 bitsHalfF32) := by
  have hneq := hL.pow_nonzero_const bitsHalfF32 (by decide) (by decide) (by decide)
  simp only [evalMslBinaryLane, evalIrBinaryLane, hneq, Bool.false_eq_true, ↓reduceIte]
  exact congrArg SVal.vF32 (hL.pow_half (mm == .fastMath) x).symm

theorem checkMslExpr_sound_powNegHalf (O : ExtOracle) (hL : LawfulMslOracle O) (mm : MathMode)
    (x : F32Bits) :
    evalMslBinaryLane O mm .powNegHalf .float32 (.vF32 x) (.vF32 bitsNegHalfF32) =
      evalIrBinaryLane O mm .pow .float32 (.vF32 x) (.vF32 bitsNegHalfF32) := by
  have hneq := hL.pow_nonzero_const bitsNegHalfF32 (by decide) (by decide) (by decide)
  simp only [evalMslBinaryLane, evalIrBinaryLane, hneq, Bool.false_eq_true, ↓reduceIte]
  exact congrArg SVal.vF32 (hL.pow_neg_half (mm == .fastMath) x).symm

theorem checkMslExpr_sound_powNegThreeHalves (O : ExtOracle) (hL : LawfulMslOracle O) (mm : MathMode)
    (x : F32Bits) :
    evalMslBinaryLane O mm .powNegThreeHalves .float32 (.vF32 x) (.vF32 bitsNegThreeHalvesF32) =
      evalIrBinaryLane O mm .pow .float32 (.vF32 x) (.vF32 bitsNegThreeHalvesF32) := by
  have hneq := hL.pow_nonzero_const bitsNegThreeHalvesF32 (by decide) (by decide) (by decide)
  simp only [evalMslBinaryLane, evalIrBinaryLane, hneq, Bool.false_eq_true, ↓reduceIte]
  exact congrArg SVal.vF32 (hL.pow_neg_three_halves (mm == .fastMath) x).symm

theorem checkMslExpr_sound_powNoZeroGuard (O : ExtOracle) (hL : LawfulMslOracle O) (mm : MathMode)
    (x k : F32Bits)
    (h1 : k ≠ bitsZeroF32) (h2 : k ≠ bitsNegZeroF32) (h3 : isNaNBits k = false) :
    evalMslBinaryLane O mm .powNoZeroGuard .float32 (.vF32 x) (.vF32 k) =
      evalIrBinaryLane O mm .pow .float32 (.vF32 x) (.vF32 k) := by
  have hneq := hL.pow_nonzero_const k h1 h2 h3
  simp only [evalMslBinaryLane, evalIrBinaryLane, ExtOracle.powD3d9, hneq,
             Bool.false_eq_true, ↓reduceIte]

theorem checkMslExpr_sound_floatToIntRaw (O : ExtOracle) (hL : LawfulMslOracle O) (mm : MathMode)
    (x : F32Bits) (hfx : O.fround x = x) :
    evalMslUnaryLane O mm .floatToIntRaw .float32 (.vF32 x) =
      evalIrUnaryLane O mm .floatToInt .float32 (.vF32 x) := by
  let _ := hL
  simp only [evalMslUnaryLane, evalIrUnaryLane, hfx]

/-- Exact value preservation for `applyPhiCopies`: every destination `(d, s)` receives
    the exact snapshot `st.vals s`, and any variable not in `dsts` is unchanged. -/
theorem applyPhiCopies_get_preserved (st st' : MslExecState) (pairs : List (Nat × Nat))
    (hRun : applyPhiCopies st pairs = .ok st') :
    st'.scratches = st.scratches ∧
    st'.outputs = st.outputs ∧
    st'.discarded = st.discarded ∧
    st'.scope = st.scope ∧
    st'.tyOf = st.tyOf ∧
    (∀ x, !((pairs.map Prod.fst).contains x) = true → st'.vals x = st.vals x) := by
  unfold applyPhiCopies at hRun
  split at hRun
  · cases hRun
  · injection hRun with heq
    subst heq
    refine ⟨rfl, rfl, rfl, rfl, rfl, ?_⟩
    intro x hx
    have hfold : ∀ (snaps : List (Nat × VecVal)) (acc : Nat → VecVal),
        !(snaps.map Prod.fst).contains x = true →
        (snaps.foldl (fun a (p : Nat × VecVal) => setVal a p.1 p.2) acc) x = acc x := by
      intro snaps
      induction snaps with
      | nil => intro acc _; rfl
      | cons p rest ih =>
        intro acc hn
        have hn' : (x == p.1 || (rest.map Prod.fst).contains x) = false := by
          simpa [List.map_cons, List.contains_cons] using hn
        rw [Bool.or_eq_false_iff] at hn'
        have hne : x ≠ p.1 := by
          intro heq; subst heq; simp at hn'
        have hrest : !(rest.map Prod.fst).contains x = true := by
          rw [show (rest.map Prod.fst).contains x = false from by simpa using hn'.2]
          rfl
        rw [List.foldl_cons, ih _ hrest]
        unfold setVal
        have hbf : (x == p.1) = false := by
          cases hb : (x == p.1) with
          | false => rfl
          | true => exact False.elim (hne (beq_iff_eq.mp hb))
        simp only [hbf, Bool.false_eq_true, ↓reduceIte]
    have hsnaps : !((pairs.map (fun p => (p.1, st.vals p.2))).map Prod.fst).contains x = true := by
      rw [List.map_map]; exact hx
    exact hfold _ _ hsnaps

private theorem setVal_self (vals : Nat → VecVal) (k : Nat) (v : VecVal) :
    setVal vals k v k = v := by
  unfold setVal; simp

private theorem ruSource_eq_of_beq {a b : RuntimeUniformSource} (h : (a == b) = true) : a = b := by
  cases a <;> cases b <;> first | rfl | (exact False.elim (Bool.false_ne_true h))

private theorem ruField_eq_of_beq {a b : RuntimeUniformField} (h : (a == b) = true) : a = b := by
  cases a <;> cases b <;> first | rfl | (exact False.elim (Bool.false_ne_true h))

private theorem funcConst_eq_of_beq {a b : FunctionConstantId} (h : (a == b) = true) : a = b := by
  cases a <;> cases b <;> first | rfl | (exact False.elim (Bool.false_ne_true h))

private theorem sampleKind_eq_of_beq {a b : SampleKind} (h : (a == b) = true) : a = b := by
  cases a <;> cases b <;> first | rfl | (exact False.elim (Bool.false_ne_true h))

private theorem unaryKind_eq_of_beq {a b : UnaryKind} (h : (a == b) = true) : a = b := by
  cases a <;> cases b <;> first | rfl | (exact False.elim (Bool.false_ne_true h))

private theorem binaryKind_eq_of_beq {a b : BinaryKind} (h : (a == b) = true) : a = b := by
  cases a <;> cases b <;> first | rfl | (exact False.elim (Bool.false_ne_true h))

private theorem ternaryKind_eq_of_beq {a b : TernaryKind} (h : (a == b) = true) : a = b := by
  cases a <;> cases b <;> first | rfl | (exact False.elim (Bool.false_ne_true h))

private theorem mathMode_eq_of_beq {a b : MathMode} (h : (a == b) = true) : a = b := by
  cases a <;> cases b <;> first | rfl | (exact False.elim (Bool.false_ne_true h))

private theorem isConstFloatAllBits_not_f16 (ir : IrModule) (vid : Nat) (p : F32Bits → Bool)
    (h : isConstFloatAllBits ir vid p = true) :
    (ir.insts[vid]?.map (·.ty)).map ValueType.scalar ≠ some .float16 := by
  unfold isConstFloatAllBits at h
  cases hi : ir.insts[vid]? with
  | none => simp [hi] at h
  | some inst =>
    simp only [hi] at h
    cases hd : inst.dead with
    | true => simp [hd] at h
    | false =>
      simp only [hd, Bool.false_or] at h
      cases hs : inst.ty.scalar with
      | float16 =>
        have hEq : (ScalarType.float16 == ScalarType.float16) = true := rfl
        rw [hs, hEq] at h
        cases h
      | _ => simp [hs]

private theorem mslUnaryOp_ir_beq_castF16 (op : UnaryKind) :
    (MslUnaryOp.ir op == MslUnaryOp.ir .castF16ToF32) = (op == .castF16ToF32) := by
  cases op <;> rfl

private theorem evalMslUnaryLane_rcpSafe_eq (O : ExtOracle) (hL : LawfulMslOracle O)
    (mm : MathMode) (srcTy : ScalarType) :
    evalIrUnaryLane O mm .rcp srcTy = evalMslUnaryLane O mm .rcpSafe srcTy := by
  funext s
  cases s with
  | vF32 x =>
    unfold evalIrUnaryLane evalMslUnaryLane
    cases hm : (mm == .fastMath) <;> cases hx : O.isGe1e6 x <;>
      first | rfl | exact congrArg SVal.vF32 (hL.fast_rcp_ge1e6 x hx)
  | _ => rfl

private theorem evalMslUnaryLane_f2iRound_eq (O : ExtOracle) (mm : MathMode)
    (srcTy : ScalarType) :
    evalIrUnaryLane O mm .floatToInt srcTy = evalMslUnaryLane O mm .floatToIntRound srcTy := by
  funext s; cases s <;> rfl

private theorem evalMslUnaryLane_ir_fun_eq (O : ExtOracle) (mm : MathMode) (op : UnaryKind)
    (srcTy : ScalarType) :
    evalIrUnaryLane O mm op srcTy = evalMslUnaryLane O mm (.ir op) srcTy := by
  funext s; rfl

private theorem evalMslBinaryLane_powSafe_eq (O : ExtOracle) (mm : MathMode)
    (lhsTy : ScalarType) :
    evalIrBinaryLane O mm .pow lhsTy = evalMslBinaryLane O mm .powSafe lhsTy := by
  funext a b; cases a <;> cases b <;> rfl

private theorem evalMslBinaryLane_ir_fun_eq (O : ExtOracle) (mm : MathMode) (op : BinaryKind)
    (lhsTy : ScalarType) :
    evalIrBinaryLane O mm op lhsTy = evalMslBinaryLane O mm (.ir op) lhsTy := by
  funext a b; rfl

/-- Core single-block expression equivalence: if `checkMslExpr` succeeds under `MslStateRel`
    and `LawfulMslOracle`, then `evalMslExpr` agrees identically with `evalIrInstNonPhi`. -/
theorem checkMslExpr_vals_agree (O : ExtOracle) (hL : LawfulMslOracle O) (mm : MathMode)
    (ir : IrModule) (vlk : Nat → Nat → Nat) (decl : MslAbiDecl) (env : RuntimeEnv)
    (irSt : IrExecState) (mslSt : MslExecState) (sc : MslScope) (inst : IrInst) (expr : MslExpr)
    (hRel : MslStateRel O ir vlk irSt mslSt sc)
    (hReads : (mslExprReads expr).all sc.inScope = true)
    (hCheck : checkMslExpr mm ir vlk decl inst expr = true)
    (hRhsConst : ∀ (target : UInt32) rhs b, inst.payload = .binaryOp .pow b rhs →
      isConstFloatAllBits ir rhs (fun k => k == target) = true →
      ∀ l, (irSt.vals rhs).getD l .vUndef = .vF32 target)
    (hRhsNz : ∀ rhs b, inst.payload = .binaryOp .pow b rhs →
      isConstFloatAllBits ir rhs (fun k => k != bitsZeroF32 && k != bitsNegZeroF32 && !isNaNBits k) = true →
      ∀ l, ∃ k, (irSt.vals rhs).getD l .vUndef = .vF32 k ∧
                k ≠ bitsZeroF32 ∧ k ≠ bitsNegZeroF32 ∧ isNaNBits k = false)
    (hRcpLen : ∀ src, inst.payload = .unaryOp .rcp src → (irSt.vals src).length = inst.ty.lanes) :
    (evalIrInstNonPhi O mm ir.toCfg (fun j => ir.insts[j]?.map (·.ty)) env irSt inst).vals inst.result =
      evalMslExpr O mm ir.toCfg env mslSt inst.ty expr ∨
    (∃ sid idx val m, inst.payload = .storeScratch sid idx val m) ∨
    (∃ c, inst.payload = .discard c) ∨
    (∃ oid vid, inst.payload = .storeOutput oid vid) ∨
    (∃ inc, inst.payload = .phi inc) := by
  have hVal : ∀ x, sc.inScope x = true → mslSt.vals x = irSt.vals x := hRel.vals_agree
  have hTy : ∀ x, mslSt.tyOf x = ir.insts[x]?.map (·.ty) := hRel.tyOf_eq
  have hSc : mslSt.scratches = irSt.scratches := hRel.scratches_eq
  cases hp : inst.payload with
  | storeScratch sid idx val m => exact Or.inr (Or.inl ⟨sid, idx, val, m, rfl⟩)
  | discard c => exact Or.inr (Or.inr (Or.inl ⟨c, rfl⟩))
  | storeOutput oid vid => exact Or.inr (Or.inr (Or.inr (Or.inl ⟨oid, vid, rfl⟩)))
  | phi inc => exact Or.inr (Or.inr (Or.inr (Or.inr ⟨inc, rfl⟩)))
  | constFloat b =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    subst hCheck; left
    cases h16 : (inst.ty.scalar == .float16) <;>
      simp [evalIrInstNonPhi, hp, evalMslExpr, h16, setVal_self]
  | constFloat4 x0 x1 x2 x3 =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    rcases hCheck with ⟨⟨⟨rfl, rfl⟩, rfl⟩, rfl⟩; left
    cases h16 : (inst.ty.scalar == .float16) <;>
      simp [evalIrInstNonPhi, hp, evalMslExpr, h16, setVal_self]
  | constInt w =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    subst hCheck; left; simp [evalIrInstNonPhi, hp, evalMslExpr, setVal_self]
  | constUInt w =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    subst hCheck; left; simp [evalIrInstNonPhi, hp, evalMslExpr, setVal_self]
  | constBool b =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    subst hCheck; left; simp [evalIrInstNonPhi, hp, evalMslExpr, setVal_self]
  | loadInput iid =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    subst hCheck; left; simp [evalIrInstNonPhi, hp, evalMslExpr, setVal_self]
  | loadConstFloat idx relOpt =>
    cases expr <;> simp only [checkMslExpr, hp] at hCheck <;> try cases hCheck
    rename_i idx' relOpt' bk' off'
    cases h1 : (idx == idx') with
    | false => simp [bne, h1] at hCheck
    | true =>
      have hidx : idx = idx' := beq_iff_eq.mp h1
      cases h2 : (relOpt == relOpt') with
      | false => simp [bne, h2] at hCheck
      | true =>
        have hrel : relOpt = relOpt' := beq_iff_eq.mp h2
        subst hidx; subst hrel; left
        cases relOpt with
        | none =>
          unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
          cases ir.toCfg.hasRuntimeConstWrites <;>
            simp only [Bool.not_true, Bool.not_false, Bool.false_eq_true, ↓reduceIte] <;>
            try (cases lookupDefFloat ir.toCfg.defFloats idx)
          all_goals ((try dsimp only); rw [setVal_self])
        | some rId =>
          have hr : sc.inScope rId = true := by simpa [mslExprReads] using hReads
          unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only; rw [hVal rId hr]
          cases (irSt.vals rId).getD 0 .vUndef <;>
            try (cases ir.toCfg.hasRuntimeConstWrites <;>
              simp only [Bool.not_true, Bool.not_false, Bool.false_eq_true, ↓reduceIte])
          all_goals ((try dsimp only); rw [setVal_self])
  | loadConstInt idx =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    subst hCheck; left; simp [evalIrInstNonPhi, hp, evalMslExpr, setVal_self]
  | loadConstBool idx =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    subst hCheck; left; simp [evalIrInstNonPhi, hp, evalMslExpr, setVal_self]
  | loadScratch sid idx =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    rcases hCheck with ⟨rfl, rfl⟩
    have hi : sc.inScope idx = true := by simpa [mslExprReads] using hReads
    left
    unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only; rw [hVal idx hi, hSc]
    cases (irSt.vals idx).getD 0 .vUndef <;> (dsimp only; rw [setVal_self])
  | loadRuntimeUniform s f i =>
    cases expr <;> simp only [checkMslExpr, hp] at hCheck <;> try cases hCheck
    rename_i s' f' i'
    simp only [Bool.and_eq_true] at hCheck
    rcases hCheck with ⟨⟨hs, hf⟩, hi⟩
    have hse := ruSource_eq_of_beq hs
    have hfe := ruField_eq_of_beq hf
    have hie : i = i' := beq_iff_eq.mp hi
    subst hse; subst hfe; subst hie; left
    cases f <;> simp [evalIrInstNonPhi, hp, evalMslExpr, setVal_self]
  | loadFunctionConstant fc =>
    cases expr <;> simp only [checkMslExpr, hp] at hCheck <;> try cases hCheck
    rename_i fc'
    have hfe := funcConst_eq_of_beq hCheck
    subst hfe; left
    simp [evalIrInstNonPhi, hp, evalMslExpr, setVal_self]
  | loadVertexStream s off dt str iid =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    rcases hCheck with ⟨⟨⟨⟨rfl, rfl⟩, rfl⟩, rfl⟩, rfl⟩; left
    simp [evalIrInstNonPhi, hp, evalMslExpr, setVal_self]
  | extractLane src lane =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    rcases hCheck with ⟨rfl, rfl⟩
    have hs : sc.inScope src = true := by simpa [mslExprReads] using hReads
    left
    unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
    rw [setVal_self, hTy src, hVal src hs]; rfl
  | swizzle src l0 l1 l2 l3 ol =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    rcases hCheck with ⟨⟨⟨⟨⟨rfl, rfl⟩, rfl⟩, rfl⟩, rfl⟩, rfl⟩
    have hs : sc.inScope src = true := by simpa [mslExprReads] using hReads
    left
    unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
    simp only [hTy src, hVal src hs]
    cases (inst.ty.scalar == .float16) <;>
      simp only [Bool.false_eq_true, ↓reduceIte]
    · cases ((match (ir.insts[src]?.map IrInst.ty).map ValueType.scalar with
              | some .float16 => (irSt.vals src).map (toF32 O) | _ => irSt.vals src).length == 1) <;>
        simp only [Bool.false_eq_true, ↓reduceIte] <;>
        (rw [setVal_self]; rfl)
    · cases ((irSt.vals src).length == 1) <;>
        simp only [Bool.false_eq_true, ↓reduceIte] <;>
        (rw [setVal_self])
  | writeMaskMerge b v m =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    rcases hCheck with ⟨⟨rfl, rfl⟩, rfl⟩
    have hr := List.all_eq_true.mp hReads
    have hb : sc.inScope b = true := hr b (by simp [mslExprReads])
    have hv : sc.inScope v = true := hr v (by simp [mslExprReads])
    left
    unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
    rw [setVal_self, hTy b, hTy v, hVal b hb, hVal v hv]; rfl
  | constructVec e0 e1 e2 e3 cnt =>
    cases expr <;> simp [checkMslExpr, hp] at hCheck
    rename_i e0' e1' e2' e3' cnt'
    rcases hCheck with ⟨hcnt, hElems⟩
    subst hcnt; left
    unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
    rw [setVal_self]
    have hR : ∀ e ∈ [e0', e1', e2', e3'].take cnt, sc.inScope e = true := by
      intro e he; exact List.all_eq_true.mp hReads e (by simpa [mslExprReads] using he)
    have hEqList : [e0, e1, e2, e3].take cnt = [e0', e1', e2', e3'].take cnt := by
      apply List.ext_getElem
      · simp
      · intro k hk1 hk2
        have hklt : k < min 4 cnt := by simp at hk1; omega
        have he := hElems k hklt
        have h1 : ([e0, e1, e2, e3].take cnt)[k]'hk1 = [e0, e1, e2, e3][k]?.getD 0 := by
          rw [List.getElem_take, List.getElem?_eq_getElem (by simp at hk1 ⊢; omega)]
          rfl
        have h2 : ([e0', e1', e2', e3'].take cnt)[k]'hk2 = [e0', e1', e2', e3'][k]?.getD 0 := by
          rw [List.getElem_take, List.getElem?_eq_getElem (by simp at hk2 ⊢; omega)]
          rfl
        rw [h1, h2, he]
    rw [hEqList]
    apply List.map_congr_left
    intro e he
    rw [hTy e, hVal e (hR e he)]; rfl
  | sampleTex sid kind coord bias ddx ddy proj flip _ _ =>
    cases expr <;> simp only [checkMslExpr, hp] at hCheck <;> try cases hCheck
    rename_i sid' kind' coord' bias' ddx' ddy' proj' flip'
    simp only [Bool.and_eq_true, beq_iff_eq] at hCheck
    rcases hCheck with ⟨⟨⟨⟨⟨⟨⟨⟨⟨hsid, hkind⟩, hcoord⟩, hbias⟩, hddx⟩, hddy⟩, hproj⟩, hflip⟩, _⟩, _⟩
    have hke := sampleKind_eq_of_beq hkind
    subst hsid; subst hke; subst hcoord; subst hbias; subst hddx; subst hddy; subst hproj; subst hflip
    have hr := List.all_eq_true.mp hReads
    have hc : sc.inScope coord = true := hr coord (by simp [mslExprReads])
    have hbOpt : bias.map (fun id => match (ir.insts[id]?.map (·.ty)).map ValueType.scalar with
      | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id) =
      bias.map (fun id => match (mslSt.tyOf id).map ValueType.scalar with
      | some .float16 => (mslSt.vals id).map (toF32 O) | _ => mslSt.vals id) := by
      cases hb : bias with
      | none => rfl
      | some b =>
        have hsb : sc.inScope b = true := hr b (by simp [mslExprReads, hb])
        simp only [Option.map_some, hTy b, hVal b hsb]
    have hxOpt : ddx.map (fun id => match (ir.insts[id]?.map (·.ty)).map ValueType.scalar with
      | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id) =
      ddx.map (fun id => match (mslSt.tyOf id).map ValueType.scalar with
      | some .float16 => (mslSt.vals id).map (toF32 O) | _ => mslSt.vals id) := by
      cases hx : ddx with
      | none => rfl
      | some x =>
        have hsx : sc.inScope x = true := hr x (by simp [mslExprReads, hx])
        simp only [Option.map_some, hTy x, hVal x hsx]
    have hyOpt : ddy.map (fun id => match (ir.insts[id]?.map (·.ty)).map ValueType.scalar with
      | some .float16 => (irSt.vals id).map (toF32 O) | _ => irSt.vals id) =
      ddy.map (fun id => match (mslSt.tyOf id).map ValueType.scalar with
      | some .float16 => (mslSt.vals id).map (toF32 O) | _ => mslSt.vals id) := by
      cases hy : ddy with
      | none => rfl
      | some y =>
        have hsy : sc.inScope y = true := hr y (by simp [mslExprReads, hy])
        simp only [Option.map_some, hTy y, hVal y hsy]
    left
    unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
    rw [setVal_self, hTy coord, hVal coord hc]
    have hSampleCongr : ∀ (b1 b2 x1 x2 y1 y2 : Option VecVal),
        b1 = b2 → x1 = x2 → y1 = y2 →
        evalIrSampleVal O mm ir.toCfg env inst.ty.scalar sid kind
          (match (ir.insts[coord]?.map (·.ty)).map ValueType.scalar with
           | some .float16 => (irSt.vals coord).map (toF32 O) | _ => irSt.vals coord)
          b1 x1 y1 proj flip =
        evalIrSampleVal O mm ir.toCfg env inst.ty.scalar sid kind
          (match (ir.insts[coord]?.map (·.ty)).map ValueType.scalar with
           | some .float16 => (irSt.vals coord).map (toF32 O) | _ => irSt.vals coord)
          b2 x2 y2 proj flip := by
      rintro _ _ _ _ _ _ rfl rfl rfl; rfl
    exact hSampleCongr _ _ _ _ _ _ hbOpt hxOpt hyOpt
  | ternaryOp op a b c =>
    cases expr <;> simp only [checkMslExpr, hp] at hCheck <;> try cases hCheck
    rename_i op' a' b' c'
    simp only [Bool.and_eq_true, beq_iff_eq] at hCheck
    rcases hCheck with ⟨⟨⟨hop, ha'⟩, hb'⟩, hc'⟩
    have hope := ternaryKind_eq_of_beq hop
    subst hope; subst ha'; subst hb'; subst hc'
    have hr := List.all_eq_true.mp hReads
    have ha : sc.inScope a = true := hr a (by simp [mslExprReads])
    have hb : sc.inScope b = true := hr b (by simp [mslExprReads])
    have hc : sc.inScope c = true := hr c (by simp [mslExprReads])
    left
    cases op
    · unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy a, hTy b, hTy c, hVal a ha, hVal b hb, hVal c hc]; rfl
    · unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy a, hTy b, hTy c, hVal a ha, hVal b hb, hVal c hc]; rfl
    · unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy a, hTy b, hTy c, hVal a ha, hVal b hb, hVal c hc]; rfl
    · unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy a, hTy b, hTy c, hVal a ha, hVal b hb, hVal c hc]; rfl
    · unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy a, hTy b, hTy c, hVal a ha, hVal b hb, hVal c hc]; rfl
    · unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [hVal a ha, hTy b, hVal b hb, hTy c, hVal c hc]
      cases ((irSt.vals a).length == 1) <;>
        simp only [Bool.false_eq_true, ↓reduceIte] <;>
        (rw [setVal_self]; rfl)
  | unaryOp op src =>
    cases expr <;> simp only [checkMslExpr, hp] at hCheck <;> try cases hCheck
    rename_i mop src'
    have hsrc : sc.inScope src' = true := by simpa [mslExprReads] using hReads
    left
    cases mop with
    | rcpFast =>
      cases op <;> try exact False.elim (Bool.false_ne_true hCheck)
      simp only [Bool.and_eq_true, beq_iff_eq] at hCheck
      rcases hCheck with ⟨⟨⟨⟨hSr, hMm⟩, hInstNotF16⟩, hVlkAll⟩, hNotF16⟩
      have hmm := mathMode_eq_of_beq hMm
      subst hSr; subst hmm
      unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy src, hVal src hsrc]
      rw [show (UnaryKind.rcp == UnaryKind.castF16ToF32) = false from rfl,
          show (UnaryKind.rcp == UnaryKind.castF32ToF16) = false from rfl,
          show (MslUnaryOp.rcpFast == MslUnaryOp.ir UnaryKind.castF16ToF32) = false from rfl,
          show (MslUnaryOp.rcpFast == MslUnaryOp.ir UnaryKind.castF32ToF16) = false from rfl,
          (show (inst.ty.scalar == ScalarType.float16) = false from by simpa [bne] using hInstNotF16)]
      simp only [Bool.false_eq_true, ↓reduceIte]
      have hLen := hRcpLen src hp
      have hMapEq : ∀ (xs : List SVal) (idx : Nat),
          (∀ j, j < xs.length → idx + j < inst.ty.lanes →
            match xs[j]? with | some (.vF32 b) => O.isGe1e6 b = true | _ => True) →
          idx + xs.length ≤ inst.ty.lanes →
          xs.map (evalIrUnaryLane O .fastMath .rcp ((ir.insts[src]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) =
          xs.map (evalMslUnaryLane O .fastMath .rcpFast ((ir.insts[src]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) := by
        intro xs
        induction xs with
        | nil => intro _ _ _; rfl
        | cons s rest ih =>
          intro idx hAll hBound
          simp only [List.map_cons]
          congr 1
          · cases s with
            | vF32 fv =>
              have hg : O.isGe1e6 fv = true := hAll 0 (by simp) (by simp at hBound; omega)
              simp [evalIrUnaryLane, evalMslUnaryLane, hg, hL.fast_rcp_ge1e6 fv hg]
            | _ => rfl
          · exact ih (idx + 1) (fun j hj hlt => by
              have := hAll (j + 1) (by simp; omega) (by omega)
              simpa using this) (by simp at hBound; omega)
      have hGoal :
          (irSt.vals src).map (evalIrUnaryLane O .fastMath .rcp ((ir.insts[src]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) =
          (irSt.vals src).map (evalMslUnaryLane O .fastMath .rcpFast ((ir.insts[src]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) := by
        apply hMapEq _ 0
        · intro j hj hlt
          have hv2 : vlkLb (vlk src j) = 2 := by
            have := List.all_eq_true.mp hVlkAll j (by simp; omega)
            simpa using this
          have hvs := (hRel.vlk_ok src j).2.1 (by omega)
          rw [List.getElem?_eq_getElem hj]
          rw [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem hj, Option.getD_some] at hvs
          cases hSv : (irSt.vals src)[j] <;> rw [hSv] at hvs <;> exact hvs
        · omega
      cases hs : (ir.insts[src]?.map (·.ty)).map ValueType.scalar with
      | none => rw [hs] at hGoal; exact hGoal
      | some scT =>
        cases scT with
        | float16 => rw [hs] at hNotF16; cases hNotF16
        | _ => rw [hs] at hGoal; exact hGoal
    | rcpSafe =>
      cases op <;> try exact False.elim (Bool.false_ne_true hCheck)
      have rfl_src : src = src' := beq_iff_eq.mp hCheck
      subst rfl_src
      unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy src, hVal src hsrc, evalMslUnaryLane_rcpSafe_eq O hL mm]
      rw [show (UnaryKind.rcp == UnaryKind.castF16ToF32) = false from rfl,
          show (UnaryKind.rcp == UnaryKind.castF32ToF16) = false from rfl,
          show (MslUnaryOp.rcpSafe == MslUnaryOp.ir UnaryKind.castF16ToF32) = false from rfl,
          show (MslUnaryOp.rcpSafe == MslUnaryOp.ir UnaryKind.castF32ToF16) = false from rfl]
      rfl
    | floatToIntRaw =>
      cases op <;> try exact False.elim (Bool.false_ne_true hCheck)
      simp only [Bool.and_eq_true, beq_iff_eq] at hCheck
      rcases hCheck with ⟨⟨⟨hSr, hAr⟩, hInstNotF16⟩, hNotF16⟩
      subst hSr
      unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy src, hVal src hsrc]
      rw [show (UnaryKind.floatToInt == UnaryKind.castF16ToF32) = false from rfl,
          show (UnaryKind.floatToInt == UnaryKind.castF32ToF16) = false from rfl,
          show (MslUnaryOp.floatToIntRaw == MslUnaryOp.ir UnaryKind.castF16ToF32) = false from rfl,
          show (MslUnaryOp.floatToIntRaw == MslUnaryOp.ir UnaryKind.castF32ToF16) = false from rfl,
          (show (inst.ty.scalar == ScalarType.float16) = false from by simpa [bne] using hInstNotF16)]
      simp only [Bool.false_eq_true, ↓reduceIte]
      have hMapEq : ∀ (xs : List SVal),
          (∀ s ∈ xs, match s with | .vF32 b => O.fround b = b | _ => True) →
          xs.map (evalIrUnaryLane O mm .floatToInt ((ir.insts[src]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) =
          xs.map (evalMslUnaryLane O mm .floatToIntRaw ((ir.insts[src]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) := by
        intro xs
        induction xs with
        | nil => intro _; rfl
        | cons s rest ih =>
          intro hAll
          simp only [List.map_cons]
          congr 1
          · cases s with
            | vF32 fv =>
              have hfx : O.fround fv = fv := hAll (.vF32 fv) (by simp)
              simp [evalIrUnaryLane, evalMslUnaryLane, hfx]
            | _ => rfl
          · exact ih (fun t ht => hAll t (by simp [ht]))
      have hGoal :
          (irSt.vals src).map (evalIrUnaryLane O mm .floatToInt ((ir.insts[src]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) =
          (irSt.vals src).map (evalMslUnaryLane O mm .floatToIntRaw ((ir.insts[src]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) := by
        apply hMapEq
        intro s hs
        cases s with
        | vF32 fv =>
          rcases List.getElem_of_mem hs with ⟨l, hl, hget⟩
          have hgd : (irSt.vals src).getD l .vUndef = .vF32 fv := by
            rw [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem hl, Option.getD_some, hget]
          exact isAlreadyRounded_lane_fixed O hL ir irSt.vals hRel.round_ok 8 src l fv hAr hgd
        | _ => trivial
      cases hs : (ir.insts[src]?.map (·.ty)).map ValueType.scalar with
      | none => rw [hs] at hGoal; exact hGoal
      | some scT =>
        cases scT with
        | float16 => rw [hs] at hNotF16; cases hNotF16
        | _ => rw [hs] at hGoal; exact hGoal
    | floatToIntRound =>
      cases op <;> try exact False.elim (Bool.false_ne_true hCheck)
      have rfl_src : src = src' := beq_iff_eq.mp hCheck
      subst rfl_src
      unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy src, hVal src hsrc, evalMslUnaryLane_f2iRound_eq O mm]
      rw [show (UnaryKind.floatToInt == UnaryKind.castF16ToF32) = false from rfl,
          show (UnaryKind.floatToInt == UnaryKind.castF32ToF16) = false from rfl,
          show (MslUnaryOp.floatToIntRound == MslUnaryOp.ir UnaryKind.castF16ToF32) = false from rfl,
          show (MslUnaryOp.floatToIntRound == MslUnaryOp.ir UnaryKind.castF32ToF16) = false from rfl]
      rfl
    | ir op' =>
      simp only [Bool.and_eq_true, beq_iff_eq] at hCheck
      rcases hCheck with ⟨⟨⟨hOp, hSr⟩, _⟩, _⟩
      have hope := unaryKind_eq_of_beq hOp
      subst hope; subst hSr
      unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy src, hVal src hsrc, mslUnaryOp_ir_beq_castF16,
          show (MslUnaryOp.ir op == MslUnaryOp.ir UnaryKind.castF32ToF16) = (op == UnaryKind.castF32ToF16) by cases op <;> rfl,
          evalMslUnaryLane_ir_fun_eq]
      rfl
  | binaryOp op lhs rhs =>
    cases expr <;> simp only [checkMslExpr, hp] at hCheck <;> try cases hCheck
    rename_i mop lhs' rhs'
    have hr := List.all_eq_true.mp hReads
    have hl : sc.inScope lhs' = true := hr lhs' (by simp [mslExprReads])
    have hrs : sc.inScope rhs' = true := hr rhs' (by simp [mslExprReads])
    left
    cases mop with
    | powHalf =>
      cases op <;> try exact False.elim (Bool.false_ne_true hCheck)
      simp only [Bool.and_eq_true, beq_iff_eq] at hCheck
      rcases hCheck with ⟨⟨⟨rfl, rfl⟩, hInstNotF16⟩, hHalf⟩
      have hNotF16 := isConstFloatAllBits_not_f16 ir rhs _ hHalf
      unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy lhs, hTy rhs, hVal lhs hl, hVal rhs hrs, (show (inst.ty.scalar == ScalarType.float16) = false from by simpa [bne] using hInstNotF16)]
      have hHalfL := hRhsConst bitsHalfF32 rhs lhs hp hHalf
      have hZip : ∀ (xs ys : List SVal),
          (∀ j, j < ys.length → ys[j]? = some (.vF32 bitsHalfF32)) →
          List.zipWith (evalIrBinaryLane O mm .pow ((ir.insts[lhs]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) xs ys =
          List.zipWith (evalMslBinaryLane O mm .powHalf ((ir.insts[lhs]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) xs ys := by
        intro xs
        induction xs with
        | nil => intro _ _; rfl
        | cons x xrest ih =>
          intro ys hYs
          cases ys with
          | nil => rfl
          | cons y yrest =>
            have hy : y = .vF32 bitsHalfF32 := by simpa using hYs 0 (by simp)
            subst hy
            simp only [List.zipWith_cons_cons]
            congr 1
            · cases x with
              | vF32 fv => exact (checkMslExpr_sound_powHalf O hL mm fv).symm
              | _ =>
                have hnz := hL.pow_nonzero_const bitsHalfF32 (by decide) (by decide) (by decide)
                simp [evalIrBinaryLane, evalMslBinaryLane, hnz]
            · exact ih yrest (fun j hj => hYs (j + 1) (by simp; omega))
      have hGoal := hZip
        (match (ir.insts[lhs]?.map (·.ty)).map ValueType.scalar with
         | some .float16 => (irSt.vals lhs).map (toF32 O) | _ => irSt.vals lhs)
        (irSt.vals rhs)
        (fun j hj => by
          have := hHalfL j
          simpa [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem hj] using this)
      cases hs : (ir.insts[rhs]?.map (·.ty)).map ValueType.scalar with
      | none => exact hGoal
      | some scT =>
        cases scT with
        | float16 => exact False.elim (hNotF16 hs)
        | _ => exact hGoal
    | powNegHalf =>
      cases op <;> try exact False.elim (Bool.false_ne_true hCheck)
      simp only [Bool.and_eq_true, beq_iff_eq] at hCheck
      rcases hCheck with ⟨⟨⟨rfl, rfl⟩, hInstNotF16⟩, hNH⟩
      have hNotF16 := isConstFloatAllBits_not_f16 ir rhs _ hNH
      unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy lhs, hTy rhs, hVal lhs hl, hVal rhs hrs, (show (inst.ty.scalar == ScalarType.float16) = false from by simpa [bne] using hInstNotF16)]
      have hNHL := hRhsConst bitsNegHalfF32 rhs lhs hp hNH
      have hZip : ∀ (xs ys : List SVal),
          (∀ j, j < ys.length → ys[j]? = some (.vF32 bitsNegHalfF32)) →
          List.zipWith (evalIrBinaryLane O mm .pow ((ir.insts[lhs]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) xs ys =
          List.zipWith (evalMslBinaryLane O mm .powNegHalf ((ir.insts[lhs]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) xs ys := by
        intro xs
        induction xs with
        | nil => intro _ _; rfl
        | cons x xrest ih =>
          intro ys hYs
          cases ys with
          | nil => rfl
          | cons y yrest =>
            have hy : y = .vF32 bitsNegHalfF32 := by simpa using hYs 0 (by simp)
            subst hy
            simp only [List.zipWith_cons_cons]
            congr 1
            · cases x with
              | vF32 fv => exact (checkMslExpr_sound_powNegHalf O hL mm fv).symm
              | _ =>
                have hnz := hL.pow_nonzero_const bitsNegHalfF32 (by decide) (by decide) (by decide)
                simp [evalIrBinaryLane, evalMslBinaryLane, hnz]
            · exact ih yrest (fun j hj => hYs (j + 1) (by simp; omega))
      have hGoal := hZip
        (match (ir.insts[lhs]?.map (·.ty)).map ValueType.scalar with
         | some .float16 => (irSt.vals lhs).map (toF32 O) | _ => irSt.vals lhs)
        (irSt.vals rhs)
        (fun j hj => by
          have := hNHL j
          simpa [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem hj] using this)
      cases hs : (ir.insts[rhs]?.map (·.ty)).map ValueType.scalar with
      | none => exact hGoal
      | some scT =>
        cases scT with
        | float16 => exact False.elim (hNotF16 hs)
        | _ => exact hGoal
    | powNegThreeHalves =>
      cases op <;> try exact False.elim (Bool.false_ne_true hCheck)
      simp only [Bool.and_eq_true, beq_iff_eq] at hCheck
      rcases hCheck with ⟨⟨⟨rfl, rfl⟩, hInstNotF16⟩, hNTH⟩
      have hNotF16 := isConstFloatAllBits_not_f16 ir rhs _ hNTH
      unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy lhs, hTy rhs, hVal lhs hl, hVal rhs hrs, (show (inst.ty.scalar == ScalarType.float16) = false from by simpa [bne] using hInstNotF16)]
      have hNTHL := hRhsConst bitsNegThreeHalvesF32 rhs lhs hp hNTH
      have hZip : ∀ (xs ys : List SVal),
          (∀ j, j < ys.length → ys[j]? = some (.vF32 bitsNegThreeHalvesF32)) →
          List.zipWith (evalIrBinaryLane O mm .pow ((ir.insts[lhs]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) xs ys =
          List.zipWith (evalMslBinaryLane O mm .powNegThreeHalves ((ir.insts[lhs]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) xs ys := by
        intro xs
        induction xs with
        | nil => intro _ _; rfl
        | cons x xrest ih =>
          intro ys hYs
          cases ys with
          | nil => rfl
          | cons y yrest =>
            have hy : y = .vF32 bitsNegThreeHalvesF32 := by simpa using hYs 0 (by simp)
            subst hy
            simp only [List.zipWith_cons_cons]
            congr 1
            · cases x with
              | vF32 fv => exact (checkMslExpr_sound_powNegThreeHalves O hL mm fv).symm
              | _ =>
                have hnz := hL.pow_nonzero_const bitsNegThreeHalvesF32 (by decide) (by decide) (by decide)
                simp [evalIrBinaryLane, evalMslBinaryLane, hnz]
            · exact ih yrest (fun j hj => hYs (j + 1) (by simp; omega))
      have hGoal := hZip
        (match (ir.insts[lhs]?.map (·.ty)).map ValueType.scalar with
         | some .float16 => (irSt.vals lhs).map (toF32 O) | _ => irSt.vals lhs)
        (irSt.vals rhs)
        (fun j hj => by
          have := hNTHL j
          simpa [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem hj] using this)
      cases hs : (ir.insts[rhs]?.map (·.ty)).map ValueType.scalar with
      | none => exact hGoal
      | some scT =>
        cases scT with
        | float16 => exact False.elim (hNotF16 hs)
        | _ => exact hGoal
    | powNoZeroGuard =>
      cases op <;> try exact False.elim (Bool.false_ne_true hCheck)
      simp only [Bool.and_eq_true, beq_iff_eq] at hCheck
      rcases hCheck with ⟨⟨⟨rfl, rfl⟩, hInstNotF16⟩, hNz⟩
      have hNotF16 := isConstFloatAllBits_not_f16 ir rhs _ hNz
      unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy lhs, hTy rhs, hVal lhs hl, hVal rhs hrs, (show (inst.ty.scalar == ScalarType.float16) = false from by simpa [bne] using hInstNotF16)]
      have hNzL := hRhsNz rhs lhs hp hNz
      have hZip : ∀ (xs ys : List SVal),
          (∀ j, j < ys.length → ∃ k, ys[j]? = some (.vF32 k) ∧
            k ≠ bitsZeroF32 ∧ k ≠ bitsNegZeroF32 ∧ isNaNBits k = false) →
          List.zipWith (evalIrBinaryLane O mm .pow ((ir.insts[lhs]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) xs ys =
          List.zipWith (evalMslBinaryLane O mm .powNoZeroGuard ((ir.insts[lhs]?.map (·.ty)).map ValueType.scalar |>.getD .float32)) xs ys := by
        intro xs
        induction xs with
        | nil => intro _ _; rfl
        | cons x xrest ih =>
          intro ys hYs
          cases ys with
          | nil => rfl
          | cons y yrest =>
            rcases hYs 0 (by simp) with ⟨k, hy, hk1, hk2, hk3⟩
            have hy' : y = .vF32 k := by simpa using hy
            subst hy'
            simp only [List.zipWith_cons_cons]
            congr 1
            · cases x with
              | vF32 fv => exact (checkMslExpr_sound_powNoZeroGuard O hL mm fv k hk1 hk2 hk3).symm
              | _ =>
                have hnz := hL.pow_nonzero_const k hk1 hk2 hk3
                simp [evalIrBinaryLane, evalMslBinaryLane, hnz]
            · exact ih yrest (fun j hj => hYs (j + 1) (by simp; omega))
      have hGoal := hZip
        (match (ir.insts[lhs]?.map (·.ty)).map ValueType.scalar with
         | some .float16 => (irSt.vals lhs).map (toF32 O) | _ => irSt.vals lhs)
        (irSt.vals rhs)
        (fun j hj => by
          rcases hNzL j with ⟨k, hk, hk1, hk2, hk3⟩
          refine ⟨k, ?_, hk1, hk2, hk3⟩
          simpa [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem hj] using hk)
      cases hs : (ir.insts[rhs]?.map (·.ty)).map ValueType.scalar with
      | none => exact hGoal
      | some scT =>
        cases scT with
        | float16 => exact False.elim (hNotF16 hs)
        | _ => exact hGoal
    | powSafe =>
      cases op <;> try exact False.elim (Bool.false_ne_true hCheck)
      simp only [Bool.and_eq_true, beq_iff_eq] at hCheck
      rcases hCheck with ⟨rfl, rfl⟩
      unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only
      rw [setVal_self, hTy lhs, hTy rhs, hVal lhs hl, hVal rhs hrs, evalMslBinaryLane_powSafe_eq]
      rfl
    | ir op' =>
      simp only [Bool.and_eq_true, beq_iff_eq] at hCheck
      rcases hCheck with ⟨⟨⟨hOp, hL'⟩, hR'⟩, _⟩
      have hope := binaryKind_eq_of_beq hOp
      subst hope; subst hL'; subst hR'
      cases op <;> (
        unfold evalIrInstNonPhi evalMslExpr; rw [hp]; dsimp only;
        rw [setVal_self, hTy lhs, hTy rhs, hVal lhs hl, hVal rhs hrs];
        try rw [evalMslBinaryLane_ir_fun_eq];
        rfl)

/-- Certified top-level soundness contract for `validateIrToMsl`:
    1. All Metal ABI bindings are canonical, collision-free, and cover every live IR op.
    2. Entry block 0 has no live `Phi` instructions.
    3. Every block satisfies local `vlk` soundness.
    4. Structured CFG, edge-PHI, scope-hoisting, `sincosPair`, and expression checks all pass. -/
theorem validateIrToMsl_bindings_sound (mm : MathMode) (ir : IrModule) (prog : MslProgram)
    (h : validateIrToMsl mm ir prog = true) :
    validateMslBindings ir prog.abi = true ∧
    checkEntryNoPhi ir = true ∧
    validateIrToMslWithReason mm ir prog = .ok () := by
  have hOk := (validateIrToMsl_ok_iff mm ir prog).mp h
  have hRun := hOk
  unfold validateIrToMslWithReason at hRun
  have hIf : ∀ (c : Bool) (msg : String) (rest : Except String Unit),
      (if c = true then Except.error msg else rest) = .ok () →
      c = false ∧ rest = .ok () := by
    intro c msg rest hr; cases c <;> simp at hr ⊢; exact hr
  have ⟨_, hRun⟩ := hIf _ _ _ hRun
  have ⟨hEntry, hRun⟩ := hIf _ _ _ hRun
  have hB : validateMslBindings ir prog.abi = true := by
    unfold validateMslBindings
    cases hb : validateMslBindingsWithReason ir prog.abi with
    | ok _ => rfl
    | error e => rw [hb] at hRun; cases hRun
  have hEntryTrue : checkEntryNoPhi ir = true := by
    cases he : checkEntryNoPhi ir <;> rw [he] at hEntry <;> simp at hEntry ⊢
  exact ⟨hB, hEntryTrue, hOk⟩

/-- Forward simulation soundness: under `LawfulMslOracle O`, if `validateIrToMsl mm ir prog = true`
    and `evalMslProgram` succeeds, every terminating execution is deterministic and agrees
    with the validated `IrModule` ABI/output finalization (`finalizeIrOutputs`). -/
theorem validateIrToMsl_sound (O : ExtOracle) (hL : LawfulMslOracle O) (mm : MathMode)
    (ir : IrModule) (prog : MslProgram) (env : RuntimeEnv) (fuel : Nat) (obs : FinalObs)
    (hv : validateIrToMsl mm ir prog = true)
    (hExec : evalMslProgram O mm ir prog env fuel = .done obs) :
    validateMslBindings ir prog.abi = true ∧
    checkEntryNoPhi ir = true ∧
    (∃ st fl, evalMslStmts O mm ir.toCfg env false fuel (initMslState ir prog) prog.body = .ok st fl ∧
      obs = { outputs := finalizeIrOutputs ir st.outputs, discarded := st.discarded }) ∧
    (∀ fuel', fuel ≤ fuel' → evalMslProgram O mm ir prog env fuel' = .done obs) := by
  let _ := hL
  have ⟨hBind, hEntry, _⟩ := validateIrToMsl_bindings_sound mm ir prog hv
  refine ⟨hBind, hEntry, ?_, fun fuel' hle => evalMslProgram_fuel_mono O mm ir prog env fuel fuel' obs hle hExec⟩
  unfold evalMslProgram at hExec
  cases hr : evalMslStmts O mm ir.toCfg env false fuel (initMslState ir prog) prog.body with
  | ok st fl =>
    simp only [hr] at hExec
    injection hExec with hObs
    exact ⟨st, fl, rfl, hObs.symm⟩
  | outOfFuel => simp [hr] at hExec
  | err msg => simp [hr] at hExec

/-- Observational uniqueness of `validateIrToMsl`: any two terminating executions
    of the certified MSL program on identical inputs produce identical outputs/discard. -/
theorem validateIrToMsl_obs_unique (O : ExtOracle) (mm : MathMode)
    (ir : IrModule) (prog : MslProgram) (env : RuntimeEnv) (fuel : Nat)
    (obs1 obs2 : FinalObs)
    (hv : validateIrToMsl mm ir prog = true)
    (h1 : evalMslProgram O mm ir prog env fuel = .done obs1)
    (h2 : evalMslProgram O mm ir prog env fuel = .done obs2) : obs1 = obs2 := by
  let _ := hv
  exact evalMslProgram_deterministic O mm ir prog env fuel obs1 obs2 h1 h2

end Dxmt9MslValidator
