import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9MslValidator.OptOracle
import Dxmt9MslValidator.MslAbi

/-!
# Certified MSL Validator — Structured `MslLang` Operational Semantics (`F-SHADER-4.1`)

Independent fuel-bounded operational semantics `evalMslProgram` over the emitted
structured MSL AST (`block`, `ifStmt`, `loopStmt`, `breakStmt`, `callStmt`,
`callRetStmt`, `returnStmt`), simultaneous `phiCopies`, lexical scope stack
enforcing `predeclaredInst`/`blockNested`, intra-block `sincosPair` fusion, and
expression variants (`rcpFast` vs `rcpSafe`, `powHalf`/`powNoZeroGuard`/`powSafe`,
`floatToIntRaw` vs `floatToIntRound`).
-/

namespace Dxmt9MslValidator

open Dxmt9AirValidator

/-- MSL unary operators, explicitly distinguishing fast/raw vs guarded forms. -/
inductive MslUnaryOp where
  | ir (op : UnaryKind)
  | rcpFast
  | rcpSafe
  | floatToIntRaw
  | floatToIntRound
  deriving DecidableEq, Repr, BEq, Inhabited

/-- MSL binary operators, explicitly distinguishing `POW` specialization modes. -/
inductive MslBinaryOp where
  | ir (op : BinaryKind)
  | powHalf
  | powNegHalf
  | powNegThreeHalves
  | powNoZeroGuard
  | powSafe
  deriving DecidableEq, Repr, BEq, Inhabited

/-- Closed structured expression ADT corresponding 1-to-1 to emitted MSL RHS expressions. -/
inductive MslExpr where
  | constFloat (bits : F32Bits)
  | constFloat4 (b0 b1 b2 b3 : F32Bits)
  | constInt (w : UInt32)
  | constUInt (w : UInt32)
  | constBool (b : Bool)
  | loadInput (inputId : Nat)
  | loadConstFloat (index : Nat) (relAddr : Option Nat) (bankIdx : Option Nat) (localOff : Option Nat)
  | loadConstInt (index : Nat)
  | loadConstBool (index : Nat)
  | loadScratch (scratchId indexVal : Nat)
  | unaryOp (op : MslUnaryOp) (src : Nat)
  | binaryOp (op : MslBinaryOp) (lhs rhs : Nat)
  | ternaryOp (op : TernaryKind) (a b c : Nat)
  | swizzle (src l0 l1 l2 l3 outLanes : Nat)
  | extractLane (src lane : Nat)
  | constructVec (e0 e1 e2 e3 count : Nat)
  | writeMaskMerge (base value mask : Nat)
  | sampleTex (samplerId : Nat) (kind : SampleKind) (coord : Nat)
      (biasOrLod ddx ddy : Option Nat) (projected flip2D : Bool)
  | loadRuntimeUniform (source : RuntimeUniformSource) (field : RuntimeUniformField) (index : Nat)
  | loadFunctionConstant (id : FunctionConstantId)
  | loadVertexStream (stream offsetBytes d3dType staticStride inputId : Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

inductive MslAction where
  | assign (dst : Nat) (ty : ValueType) (predeclared : Bool) (expr : MslExpr)
  | sincosPair (sinDst cosDst : Nat) (ty : ValueType) (sinPredecl cosPredecl : Bool) (arg : Nat)
  | storeScratch (scratchId indexVal valueVal writeMask : Nat)
  | discard (cond : Option Nat)
  | storeOutput (outputId valueVal : Nat)
  | phiCopies (pairs : List (Nat × Nat)) -- (dst, src) executed simultaneously
  deriving DecidableEq, Repr, BEq, Inhabited

inductive MslStmt where
  | block (bid : Nat) (actions : List MslAction)
  | ifStmt (condVar : Nat) (thenBody elseBody : List MslStmt) (elsePhis : List (Nat × Nat))
  | loopStmt (headerBid exitBid : Nat) (headerActions : List MslAction)
      (contCond : Option Nat) (exitPhis : List (Nat × Nat)) (body : List MslStmt)
  | breakStmt (condVar : Option Nat) (phiCopies : List (Nat × Nat))
  | callStmt (callId exitBid : Nat) (hasRetFlag : Bool) (body : List MslStmt)
  | callRetStmt (inLoop : Bool)
  | returnStmt
  deriving Repr, Inhabited

structure MslProgram where
  abi : MslAbiDecl
  body : List MslStmt
  deriving Repr, Inhabited

def mslExprReads : MslExpr → List Nat
  | .constFloat _ | .constFloat4 _ _ _ _ | .constInt _ | .constUInt _ | .constBool _
  | .loadInput _ | .loadConstInt _ | .loadConstBool _ | .loadRuntimeUniform _ _ _
  | .loadFunctionConstant _ | .loadVertexStream _ _ _ _ _ => []
  | .loadConstFloat _ none _ _ => []
  | .loadConstFloat _ (some r) _ _ => [r]
  | .loadScratch _ idx => [idx]
  | .unaryOp _ src => [src]
  | .binaryOp _ lhs rhs => [lhs, rhs]
  | .ternaryOp _ a b c => [a, b, c]
  | .swizzle src _ _ _ _ _ => [src]
  | .extractLane src _ => [src]
  | .constructVec e0 e1 e2 e3 cnt => [e0, e1, e2, e3].take cnt
  | .writeMaskMerge b v _ => [b, v]
  | .sampleTex _ _ coord bias ddx ddy _ _ => coord :: ([bias, ddx, ddy].filterMap id)

/-- Lexical scope state: `predeclared` vars live at function top; `frames` holds
    local vars declared inside each enclosing `{ ... }` block (innermost first). -/
structure MslScope where
  predeclared : List Nat
  frames : List (List Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

def MslScope.inScope (sc : MslScope) (v : Nat) : Bool :=
  sc.predeclared.contains v || sc.frames.any (fun fr => fr.contains v)

def MslScope.pushFrame (sc : MslScope) : MslScope :=
  { sc with frames := [] :: sc.frames }

def MslScope.popFrame (sc : MslScope) : MslScope :=
  { sc with frames := sc.frames.drop 1 }

def MslScope.declareLocal (sc : MslScope) (v : Nat) : MslScope :=
  match sc.frames with
  | [] => { sc with predeclared := v :: sc.predeclared }
  | fr :: rest => { sc with frames := (v :: fr) :: rest }

structure MslExecState where
  vals : Nat → VecVal
  tyOf : Nat → Option ValueType
  scratches : Nat → Nat → VecVal
  outputs : List (Nat × VecVal)
  discarded : Bool
  scope : MslScope

inductive MslFlow where
  | normal
  | breakLoop
  | callRet
  | returnFn
  deriving DecidableEq, Repr, BEq, Inhabited

inductive MslStepResult where
  | ok (st : MslExecState) (flow : MslFlow)
  | outOfFuel
  | err (msg : String)

def evalMslUnaryLane (O : ExtOracle) (mm : MathMode) (op : MslUnaryOp)
    (srcTy : ScalarType) (s : SVal) : SVal :=
  match op, s with
  | .rcpFast, .vF32 x => .vF32 (O.fbin .div true bitsOneF32 x)
  | .rcpSafe, .vF32 x => .vF32 (O.rcpStrict x)
  | .floatToIntRaw, .vF32 x => .vI32 (O.fpToSi x)
  | .floatToIntRound, .vF32 x => .vI32 (O.fpToSi (O.fround x))
  | .ir u, sv => evalIrUnaryLane O mm u srcTy sv
  | _, _ => .vUndef

def evalMslBinaryLane (O : ExtOracle) (mm : MathMode) (op : MslBinaryOp)
    (lhsTy : ScalarType) (a b : SVal) : SVal :=
  let fm := (mm == .fastMath)
  match op, a, b with
  | .powHalf, .vF32 x, _ => .vF32 (O.fsqrt (O.fabs x))
  | .powNegHalf, .vF32 x, _ => .vF32 (O.frsq (O.fabs x))
  | .powNegThreeHalves, .vF32 x, _ =>
    let r := O.frsq (O.fabs x)
    .vF32 (O.fbin .mul fm (O.fbin .mul fm r r) r)
  | .powNoZeroGuard, .vF32 x, .vF32 y => .vF32 (O.fexp2 (O.fbin .mul fm y (O.flog2 x)))
  | .powSafe, x, .vF32 y =>
    if O.fcmp .oeq y bitsZeroF32 then .vF32 bitsOneF32
    else match x with
      | .vF32 xv => .vF32 (O.powD3d9 fm xv y)
      | _ => .vUndef
  | .ir bop, x, y => evalIrBinaryLane O mm bop lhsTy x y
  | _, _, _ => .vUndef

def evalMslExpr (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg) (env : RuntimeEnv)
    (st : MslExecState) (ty : ValueType) (expr : MslExpr) : VecVal :=
  let getValF32 := fun (id : Nat) =>
    match (st.tyOf id).map ValueType.scalar with
    | some .float16 => (st.vals id).map (toF32 O)
    | _ => st.vals id
  let getValF16 := fun (id : Nat) =>
    match (st.tyOf id).map ValueType.scalar with
    | some .float32 => (st.vals id).map (toF16 O)
    | _ => st.vals id
  let wantF16 := (ty.scalar == .float16)
  let rdVal := fun (f16 : Bool) (id : Nat) =>
    if f16 then st.vals id else getValF32 id
  match expr with
  | .constFloat b => if wantF16 then [.vF16 (f32BitsToF16Bits b)] else [.vF32 b]
  | .constFloat4 x y z w =>
    if wantF16 then
      [.vF16 (f32BitsToF16Bits x), .vF16 (f32BitsToF16Bits y),
       .vF16 (f32BitsToF16Bits z), .vF16 (f32BitsToF16Bits w)]
    else [.vF32 x, .vF32 y, .vF32 z, .vF32 w]
  | .constInt w => [.vI32 w]
  | .constUInt w => [.vI32 w]
  | .constBool b => [.vBool b]
  | .loadInput iid => evalIrLoadInput O mm cfg env iid
  | .loadConstFloat idx relOpt _ _ =>
    match relOpt with
    | none =>
      if !cfg.hasRuntimeConstWrites then
        match lookupDefFloat cfg.defFloats idx with
        | some dv => dv
        | none =>
          let effIdx := if cfg.useDirectBanks then min idx cfg.maxConstIdx else idx
          env.constFloat effIdx
      else env.constFloat idx
    | some rId =>
      match (st.vals rId).getD 0 .vUndef with
      | .vI32 rw =>
        let effIdx := clampI32Range (UInt32.ofNat idx + rw) 0 (UInt32.ofNat cfg.maxConstIdx)
        let base := env.constFloat effIdx.toNat
        if !cfg.hasRuntimeConstWrites then applyDefFloatOverlays cfg.defFloats effIdx base else base
      | _ => [.vUndef, .vUndef, .vUndef, .vUndef]
  | .loadConstInt idx =>
    let baseF4 := if cfg.useCompactInt then 0 else (if cfg.isVs then 256 else 224)
    (env.constFloat (baseF4 + idx)).map svalBitcastToI32
  | .loadConstBool idx =>
    let vol := env.runtimeUniform (if cfg.isVs then .drawVolatile else .fsVolatile) 0
    [.vBool (extractBoolFromMask (extractU32FromVec vol 3) idx)]
  | .loadScratch sid idxId =>
    match (st.vals idxId).getD 0 .vUndef with
    | .vI32 iw =>
      let cnt := cfg.scratchCounts.getD sid 1
      let cIdx := clampI32Range iw 0 (UInt32.ofNat (cnt - 1))
      st.scratches sid cIdx.toNat
    | _ => [.vUndef, .vUndef, .vUndef, .vUndef]
  | .unaryOp op src =>
    let srcTy := ((st.tyOf src).map ValueType.scalar).getD .float32
    let sv :=
      if op == .ir .castF16ToF32 then getValF16 src
      else if op == .ir .castF32ToF16 then getValF32 src
      else rdVal wantF16 src
    sv.map (evalMslUnaryLane O mm op srcTy)
  | .binaryOp op lhs rhs =>
    match op with
    | .ir .dp2 =>
      let a := rdVal wantF16 lhs; let b := rdVal wantF16 rhs
      [evalFdot2S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (b.getD 0 .vUndef) (b.getD 1 .vUndef)]
    | .ir .dp3 =>
      let a := rdVal wantF16 lhs; let b := rdVal wantF16 rhs
      [evalFdot3S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (a.getD 2 .vUndef)
                   (b.getD 0 .vUndef) (b.getD 1 .vUndef) (b.getD 2 .vUndef)]
    | .ir .dp4 =>
      let a := rdVal wantF16 lhs; let b := rdVal wantF16 rhs
      [evalFdot4S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (a.getD 2 .vUndef) (a.getD 3 .vUndef)
                   (b.getD 0 .vUndef) (b.getD 1 .vUndef) (b.getD 2 .vUndef) (b.getD 3 .vUndef)]
    | .ir .crs =>
      let fm := (mm == .fastMath)
      let a := rdVal wantF16 lhs; let b := rdVal wantF16 rhs
      let fb := if wantF16 then evalFbin16S O else evalFbinS O
      let mkC := fun i j =>
        fb .sub fm
          (fb .mul fm (a.getD i .vUndef) (b.getD j .vUndef))
          (fb .mul fm (a.getD j .vUndef) (b.getD i .vUndef))
      [mkC 1 2, mkC 2 0, mkC 0 1, if wantF16 then .vF16 bitsZeroF16 else .vF32 bitsZeroF32]
    | _ =>
      let lhsTy := ((st.tyOf lhs).map ValueType.scalar).getD .float32
      let rhsTy := ((st.tyOf rhs).map ValueType.scalar).getD .float32
      let isCmp := match op with
        | .ir .eq | .ir .ne | .ir .gt | .ir .ge | .ir .lt | .ir .le => true
        | _ => false
      let useF16 := wantF16 || (isCmp && lhsTy == .float16 && rhsTy == .float16)
      List.zipWith (evalMslBinaryLane O mm op lhsTy) (rdVal useF16 lhs) (rdVal useF16 rhs)
  | .ternaryOp op aId bId cId =>
    match op with
    | .dp2Add =>
      let fm := (mm == .fastMath)
      let av := rdVal wantF16 aId; let bv := rdVal wantF16 bId; let cv := rdVal wantF16 cId
      let dp := evalFdot2S O (av.getD 0 .vUndef) (av.getD 1 .vUndef) (bv.getD 0 .vUndef) (bv.getD 1 .vUndef)
      let fb := if wantF16 then evalFbin16S O else evalFbinS O
      [fb .add fm dp (cv.getD 0 .vUndef)]
    | .select =>
      let cond := st.vals aId; let tv := rdVal wantF16 bId; let fv := rdVal wantF16 cId
      if cond.length == 1 then
        match cond.getD 0 .vUndef with
        | .vBool true => tv
        | .vBool false => fv
        | _ => List.replicate tv.length .vUndef
      else
        zipWith3 (evalIrTernaryLane O mm .select) cond tv fv
    | _ =>
      zipWith3 (evalIrTernaryLane O mm op) (rdVal wantF16 aId) (rdVal wantF16 bId) (rdVal wantF16 cId)
  | .swizzle src l0 l1 l2 l3 outLanes =>
    let sv := rdVal wantF16 src
    if sv.length == 1 then List.replicate outLanes (sv.getD 0 .vUndef)
    else ([l0, l1, l2, l3].take outLanes).map fun l => sv.getD l .vUndef
  | .extractLane src lane => [(rdVal wantF16 src).getD lane .vUndef]
  | .constructVec e0 e1 e2 e3 count =>
    ([e0, e1, e2, e3].take count).map fun e => (rdVal wantF16 e).getD 0 .vUndef
  | .writeMaskMerge baseId valId mask =>
    writeMaskMergeVec (rdVal wantF16 baseId) (rdVal wantF16 valId) mask
  | .sampleTex sid kind coordId biasOpt ddxOpt ddyOpt proj flip2D =>
    evalIrSampleVal O mm cfg env ty.scalar sid kind
      (getValF32 coordId) (biasOpt.map getValF32) (ddxOpt.map getValF32) (ddyOpt.map getValF32)
      proj flip2D
  | .loadRuntimeUniform src field idx =>
    let f4 := env.runtimeUniform src (field.f4Index idx)
    match field with
    | .rawFloat4 | .ffpPsTextureFactor | .ffpPsStageConstant
    | .ffpPsBumpEnvMat | .progVsClipPlanes | .ffpPsFogColor => f4
    | .ffpVsScalarU32 => [svalBitcastToI32 (f4.getD (idx &&& 3) .vUndef)]
    | .samplerLodBiasValue => [f4.getD (idx &&& 3) .vUndef]
    | .ffpPsBumpEnvLum =>
      let bl := (idx &&& 1) * 2
      [f4.getD bl .vUndef, f4.getD (bl + 1) .vUndef, .vF32 bitsZeroF32, .vF32 bitsZeroF32]
    | .progVsHalfPixelFixup => [f4.getD 0 .vUndef, f4.getD 1 .vUndef]
    | .progVsClipPlaneMask | .ffpPsFogMode | .drawVolatileVertexStreamStride
    | .fsVolatileSampleMask => [svalBitcastToI32 (f4.getD 2 .vUndef)]
    | .ffpPsFogEnd => [f4.getD 2 .vUndef]
    | .progVsPointSize | .ffpPsFogDensity => [f4.getD 3 .vUndef]
    | .ffpPsFogSource | .drawVolatileVsBoolMask | .fsVolatilePsBoolMask =>
      [svalBitcastToI32 (f4.getD 3 .vUndef)]
    | .progVsPointSizeMin => [f4.getD 0 .vUndef]
    | .drawVolatileVertexBaseIndex | .fsVolatileAlphaTest =>
      [svalBitcastToI32 (f4.getD 0 .vUndef)]
    | .progVsPointSizeMax | .ffpPsFogStart | .fsVolatileAlphaRef => [f4.getD 1 .vUndef]
    | .drawVolatileVertexStreamOffset => [svalBitcastToI32 (f4.getD 1 .vUndef)]
    | .drawVolatileStreamInstanceDivisor => [svalBitcastToI32 (f4.getD (idx &&& 3) .vUndef)]
  | .loadFunctionConstant fcId => [.vI32 (env.funcConst fcId)]
  | .loadVertexStream stream offsetBytes d3dType _ _ =>
    evalVertexStreamDecode O mm cfg env stream offsetBytes d3dType

def applyPhiCopies (st : MslExecState) (pairs : List (Nat × Nat)) : Except String MslExecState :=
  if !pairs.all (fun (d, s) => st.scope.predeclared.contains d && st.scope.inScope s) then
    .error "phi copy uses out-of-scope variable or un-predeclared destination"
  else
    let snaps := pairs.map (fun (d, s) => (d, st.vals s))
    let vals' := snaps.foldl (fun acc (d, v) => setVal acc d v) st.vals
    .ok { st with vals := vals' }

def evalMslAction (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg) (env : RuntimeEnv)
    (st : MslExecState) (act : MslAction) : Except String MslExecState :=
  match act with
  | .assign dst ty predecl expr =>
    if !(mslExprReads expr).all st.scope.inScope then
      .error s!"out-of-scope operand in assign v{dst}"
    else if predecl && !st.scope.predeclared.contains dst then
      .error s!"predeclared assign v{dst} missing from predeclared list"
    else
      let v := evalMslExpr O mm cfg env st ty expr
      let sc' := if predecl then st.scope else st.scope.declareLocal dst
      .ok { st with vals := setVal st.vals dst v,
                    tyOf := fun k => if k == dst then some ty else st.tyOf k,
                    scope := sc' }
  | .sincosPair sinDst cosDst ty sinPredecl cosPredecl arg =>
    if !st.scope.inScope arg then .error s!"out-of-scope operand in sincos v{arg}"
    else if (sinPredecl && !st.scope.predeclared.contains sinDst) ||
            (cosPredecl && !st.scope.predeclared.contains cosDst) then
      .error "sincos predeclared flag mismatch"
    else
      let sv :=
        match (st.tyOf arg).map ValueType.scalar with
        | some .float16 => (st.vals arg).map (toF32 O)
        | _ => st.vals arg
      let sinV := sv.map (evalIrUnaryLane O mm .sin .float32)
      let cosV := sv.map (evalIrUnaryLane O mm .cos .float32)
      let sc1 := if sinPredecl then st.scope else st.scope.declareLocal sinDst
      let sc2 := if cosPredecl then sc1 else sc1.declareLocal cosDst
      .ok { st with
        vals := setVal (setVal st.vals sinDst sinV) cosDst cosV,
        tyOf := fun k => if k == sinDst || k == cosDst then some ty else st.tyOf k,
        scope := sc2 }
  | .storeScratch sid idxId valId mask =>
    if !st.scope.inScope idxId || !st.scope.inScope valId then
      .error "out-of-scope operand in storeScratch"
    else if mask == 0 then .ok st
    else match (st.vals idxId).getD 0 .vUndef with
      | .vI32 iw =>
        let cnt := cfg.scratchCounts.getD sid 1
        let cIdx := clampI32Range iw 0 (UInt32.ofNat (cnt - 1))
        let sv :=
          match (st.tyOf valId).map ValueType.scalar with
          | some .float16 => (st.vals valId).map (toF32 O)
          | _ => st.vals valId
        let merged := if mask == 0xf then sv else writeMaskMergeVec (st.scratches sid cIdx.toNat) sv mask
        .ok { st with scratches := setScratch st.scratches sid cIdx.toNat merged }
      | _ => .ok st
  | .discard none => .ok { st with discarded := true }
  | .discard (some cid) =>
    if !st.scope.inScope cid then .error "out-of-scope operand in discard"
    else if scalarBool (st.vals cid) 0 then .ok { st with discarded := true } else .ok st
  | .storeOutput outId valId =>
    if !st.scope.inScope valId then .error "out-of-scope operand in storeOutput"
    else
      let fieldIdx := (cfg.outputs[outId]?.map (·.outFieldIdx)).getD outId
      let outScalar := (cfg.outputs[outId]?.map (·.ty.scalar)).getD .float32
      let outV :=
        if outScalar == .float16 then
          match (st.tyOf valId).map ValueType.scalar with
          | some .float32 => (st.vals valId).map (toF16 O)
          | _ => st.vals valId
        else if outScalar == .float32 then
          match (st.tyOf valId).map ValueType.scalar with
          | some .float16 => (st.vals valId).map (toF32 O)
          | _ => st.vals valId
        else st.vals valId
      let filtered := st.outputs.filter (fun e => e.1 != fieldIdx)
      .ok { st with outputs := filtered ++ [(fieldIdx, outV)] }
  | .phiCopies pairs => applyPhiCopies st pairs

def evalMslActions (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg) (env : RuntimeEnv) :
    MslExecState → List MslAction → Except String MslExecState
  | st, [] => .ok st
  | st, a :: rest => do
    let st' ← evalMslAction O mm cfg env st a
    evalMslActions O mm cfg env st' rest

-- Fuel-bounded execution of structured MSL statements. Each loop iteration and
-- statement step consumes 1 fuel unit, guaranteeing totality and monotonicity.
mutual
def evalMslStmt (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg) (env : RuntimeEnv)
    (hasCallRetFlag : Bool) : Nat → MslExecState → MslStmt → MslStepResult
  | 0, _, _ => .outOfFuel
  | fuel + 1, st, stmt =>
    match stmt with
    | .block _ actions =>
      match evalMslActions O mm cfg env st actions with
      | .ok st' => .ok st' .normal
      | .error e => .err e
    | .ifStmt condVar thenBody elseBody elsePhis =>
      if !st.scope.inScope condVar then .err s!"out-of-scope if cond v{condVar}"
      else if scalarBool (st.vals condVar) 0 then
        match evalMslStmts O mm cfg env hasCallRetFlag fuel { st with scope := st.scope.pushFrame } thenBody with
        | .ok st' fl => .ok { st' with scope := st'.scope.popFrame } fl
        | other => other
      else if elseBody.isEmpty && !elsePhis.isEmpty then
        match applyPhiCopies { st with scope := st.scope.pushFrame } elsePhis with
        | .ok st' => .ok { st' with scope := st'.scope.popFrame } .normal
        | .error e => .err e
      else
        match evalMslStmts O mm cfg env hasCallRetFlag fuel { st with scope := st.scope.pushFrame } elseBody with
        | .ok st' fl => .ok { st' with scope := st'.scope.popFrame } fl
        | other => other
    | .loopStmt hdrBid _exitBid hdrActions contCond exitPhis body =>
      evalMslLoop O mm cfg env hasCallRetFlag fuel st hdrBid hdrActions contCond exitPhis body
    | .breakStmt none phis =>
      match applyPhiCopies st phis with
      | .ok st' => .ok st' .breakLoop
      | .error e => .err e
    | .breakStmt (some cid) phis =>
      if !st.scope.inScope cid then .err s!"out-of-scope break cond v{cid}"
      else if scalarBool (st.vals cid) 0 then
        match applyPhiCopies st phis with
        | .ok st' => .ok st' .breakLoop
        | .error e => .err e
      else .ok st .normal
    | .callStmt _ _exitBid hasRetFlag body =>
      match evalMslStmts O mm cfg env hasRetFlag fuel { st with scope := st.scope.pushFrame } body with
      | .ok st' .callRet => .ok { st' with scope := st'.scope.popFrame } .normal
      | .ok st' .breakLoop => .ok { st' with scope := st'.scope.popFrame } .normal
      | .ok st' fl => .ok { st' with scope := st'.scope.popFrame } fl
      | other => other
    | .callRetStmt inLoop =>
      if inLoop && !hasCallRetFlag then .err "callRet inside loop without call retFlag"
      else .ok st .callRet
    | .returnStmt => .ok st .returnFn

def evalMslLoop (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg) (env : RuntimeEnv)
    (hasCallRetFlag : Bool) : Nat → MslExecState → Nat → List MslAction →
    Option Nat → List (Nat × Nat) → List MslStmt → MslStepResult
  | 0, _, _, _, _, _, _ => .outOfFuel
  | fuel + 1, st, hdrBid, hdrActions, contCond, exitPhis, body =>
    let stEnter := { st with scope := st.scope.pushFrame }
    match evalMslActions O mm cfg env stEnter hdrActions with
    | .error e => .err e
    | .ok stHdr =>
      let exitNow :=
        match contCond with
        | none => false
        | some cid => !scalarBool (stHdr.vals cid) 0
      let condOk :=
        match contCond with
        | none => true
        | some cid => stHdr.scope.inScope cid
      if !condOk then .err "out-of-scope loop continueCond"
      else if exitNow then
        match applyPhiCopies stHdr exitPhis with
        | .ok stEx => .ok { stEx with scope := stEx.scope.popFrame } .normal
        | .error e => .err e
      else
        match evalMslStmts O mm cfg env hasCallRetFlag fuel stHdr body with
        | .ok stBody .normal =>
          evalMslLoop O mm cfg env hasCallRetFlag fuel { stBody with scope := stBody.scope.popFrame }
            hdrBid hdrActions contCond exitPhis body
        | .ok stBody .breakLoop => .ok { stBody with scope := stBody.scope.popFrame } .normal
        | .ok stBody .callRet =>
          if hasCallRetFlag then .ok { stBody with scope := stBody.scope.popFrame } .callRet
          else .err "callRet propagated out of loop without retFlag"
        | .ok stBody .returnFn => .ok { stBody with scope := stBody.scope.popFrame } .returnFn
        | other => other

def evalMslStmts (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg) (env : RuntimeEnv)
    (hasCallRetFlag : Bool) : Nat → MslExecState → List MslStmt → MslStepResult
  | 0, _, _ => .outOfFuel
  | fuel + 1, st, [] =>
    let _ := fuel; .ok st .normal
  | fuel + 1, st, s :: rest =>
    match evalMslStmt O mm cfg env hasCallRetFlag fuel st s with
    | .ok st' .normal => evalMslStmts O mm cfg env hasCallRetFlag fuel st' rest
    | other => other
end

def initMslState (ir : IrModule) (prog : MslProgram) : MslExecState :=
  { vals := fun _ => []
    tyOf := fun k => ir.insts[k]?.map (·.ty)
    scratches := fun _ _ => [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32]
    outputs := []
    discarded := false
    scope := { predeclared := prog.abi.predeclared, frames := [] } }

def evalMslProgram (O : ExtOracle) (mm : MathMode) (ir : IrModule) (prog : MslProgram)
    (env : RuntimeEnv) (fuel : Nat) : EvalResult :=
  match evalMslStmts O mm ir.toCfg env false fuel (initMslState ir prog) prog.body with
  | .ok st _ => .done { outputs := finalizeIrOutputs ir st.outputs, discarded := st.discarded }
  | .outOfFuel => .outOfFuel
  | .err msg => .err msg

-- Fuel monotonicity for `evalMslStmt`, `evalMslLoop`, and `evalMslStmts`.
mutual
theorem evalMslStmt_fuel_mono (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (env : RuntimeEnv) (hcf : Bool) :
    ∀ (fuel fuel' : Nat) (st : MslExecState) (s : MslStmt) (st' : MslExecState) (fl : MslFlow),
      fuel ≤ fuel' →
      evalMslStmt O mm cfg env hcf fuel st s = .ok st' fl →
      evalMslStmt O mm cfg env hcf fuel' st s = .ok st' fl
  | 0, _, _, _, _, _, _, h => by cases h
  | k + 1, fuel', st, s, st', fl, hle, hrun => by
    cases fuel' with
    | zero => omega
    | succ k' =>
      cases s with
      | block bid acts =>
        simpa [evalMslStmt] using hrun
      | ifStmt cid tb eb ep =>
        unfold evalMslStmt at hrun ⊢
        cases hsc : st.scope.inScope cid with
        | false => simp [hsc] at hrun
        | true =>
          simp only [hsc, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hrun ⊢
          cases hc : scalarBool (st.vals cid) 0 with
          | true =>
            simp only [hc, ↓reduceIte] at hrun ⊢
            cases h1 : evalMslStmts O mm cfg env hcf k { st with scope := st.scope.pushFrame } tb with
            | ok r f =>
              simp only [h1] at hrun
              have h2 := evalMslStmts_fuel_mono O mm cfg env hcf k k' _ tb r f (by omega) h1
              simp only [h2, hrun]
            | outOfFuel => simp [h1] at hrun
            | err e => simp [h1] at hrun
          | false =>
            simp only [hc, Bool.false_eq_true, ↓reduceIte] at hrun ⊢
            cases hep : (eb.isEmpty && !ep.isEmpty) with
            | true =>
              simp only [hep, ↓reduceIte] at hrun ⊢
              exact hrun
            | false =>
              simp only [hep, Bool.false_eq_true, ↓reduceIte] at hrun ⊢
              cases h1 : evalMslStmts O mm cfg env hcf k { st with scope := st.scope.pushFrame } eb with
              | ok r f =>
                simp only [h1] at hrun
                have h2 := evalMslStmts_fuel_mono O mm cfg env hcf k k' _ eb r f (by omega) h1
                simp only [h2, hrun]
              | outOfFuel => simp [h1] at hrun
              | err e => simp [h1] at hrun
      | loopStmt hb _ex ha cc ep b =>
        unfold evalMslStmt at hrun ⊢
        exact evalMslLoop_fuel_mono O mm cfg env hcf k k' st hb ha cc ep b st' fl (by omega) hrun
      | breakStmt cond phis =>
        unfold evalMslStmt at hrun ⊢
        cases cond <;> exact hrun
      | callStmt cid _ex rf b =>
        unfold evalMslStmt at hrun ⊢
        dsimp only at hrun ⊢
        cases h1 : evalMslStmts O mm cfg env rf k { st with scope := st.scope.pushFrame } b with
        | ok r f =>
          simp only [h1] at hrun
          have h2 := evalMslStmts_fuel_mono O mm cfg env rf k k' _ b r f (by omega) h1
          simp only [h2, hrun]
        | outOfFuel => simp [h1] at hrun
        | err e => simp [h1] at hrun
      | callRetStmt inL => simpa [evalMslStmt] using hrun
      | returnStmt => simpa [evalMslStmt] using hrun

theorem evalMslLoop_fuel_mono (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (env : RuntimeEnv) (hcf : Bool) :
    ∀ (fuel fuel' : Nat) (st : MslExecState) (hb : Nat) (ha : List MslAction)
      (cc : Option Nat) (ep : List (Nat × Nat)) (b : List MslStmt)
      (st' : MslExecState) (fl : MslFlow),
      fuel ≤ fuel' →
      evalMslLoop O mm cfg env hcf fuel st hb ha cc ep b = .ok st' fl →
      evalMslLoop O mm cfg env hcf fuel' st hb ha cc ep b = .ok st' fl
  | 0, _, _, _, _, _, _, _, _, _, _, h => by cases h
  | k + 1, fuel', st, hb, ha, cc, ep, b, st', fl, hle, hrun => by
    cases fuel' with
    | zero => omega
    | succ k' =>
      unfold evalMslLoop at hrun ⊢
      cases hact : evalMslActions O mm cfg env { st with scope := st.scope.pushFrame } ha with
      | error e => simp [hact] at hrun
      | ok stHdr =>
        simp only [hact] at hrun ⊢
        cases hok : (match cc with | none => true | some cid => stHdr.scope.inScope cid) with
        | false => simp [hok] at hrun
        | true =>
          simp only [hok, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hrun ⊢
          cases hex : (match cc with | none => false | some cid => !scalarBool (stHdr.vals cid) 0) with
          | true =>
            simp only [hex, ↓reduceIte] at hrun ⊢
            exact hrun
          | false =>
            simp only [hex, Bool.false_eq_true, ↓reduceIte] at hrun ⊢
            cases h1 : evalMslStmts O mm cfg env hcf k stHdr b with
            | ok stB f =>
              simp only [h1] at hrun
              have h2 := evalMslStmts_fuel_mono O mm cfg env hcf k k' stHdr b stB f (by omega) h1
              simp only [h2]
              cases f with
              | normal =>
                exact evalMslLoop_fuel_mono O mm cfg env hcf k k' _ hb ha cc ep b st' fl (by omega) hrun
              | breakLoop => exact hrun
              | callRet => exact hrun
              | returnFn => exact hrun
            | outOfFuel => simp [h1] at hrun
            | err e => simp [h1] at hrun

theorem evalMslStmts_fuel_mono (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (env : RuntimeEnv) (hcf : Bool) :
    ∀ (fuel fuel' : Nat) (st : MslExecState) (ss : List MslStmt) (st' : MslExecState) (fl : MslFlow),
      fuel ≤ fuel' →
      evalMslStmts O mm cfg env hcf fuel st ss = .ok st' fl →
      evalMslStmts O mm cfg env hcf fuel' st ss = .ok st' fl
  | 0, _, _, _, _, _, _, h => by cases h
  | k + 1, fuel', st, ss, st', fl, hle, hrun => by
    cases fuel' with
    | zero => omega
    | succ k' =>
      cases ss with
      | nil => simpa [evalMslStmts] using hrun
      | cons s rest =>
        unfold evalMslStmts at hrun ⊢
        cases h1 : evalMslStmt O mm cfg env hcf k st s with
        | ok st1 f =>
          simp only [h1] at hrun
          have h2 := evalMslStmt_fuel_mono O mm cfg env hcf k k' st s st1 f (by omega) h1
          simp only [h2]
          cases f with
          | normal => exact evalMslStmts_fuel_mono O mm cfg env hcf k k' st1 rest st' fl (by omega) hrun
          | breakLoop => exact hrun
          | callRet => exact hrun
          | returnFn => exact hrun
        | outOfFuel => simp [h1] at hrun
        | err e => simp [h1] at hrun
end

theorem evalMslProgram_fuel_mono (O : ExtOracle) (mm : MathMode) (ir : IrModule)
    (prog : MslProgram) (env : RuntimeEnv) (fuel fuel' : Nat) (obs : FinalObs)
    (hle : fuel ≤ fuel') (hrun : evalMslProgram O mm ir prog env fuel = .done obs) :
    evalMslProgram O mm ir prog env fuel' = .done obs := by
  unfold evalMslProgram at hrun ⊢
  cases h1 : evalMslStmts O mm ir.toCfg env false fuel (initMslState ir prog) prog.body with
  | ok st fl =>
    simp only [h1] at hrun
    have h2 := evalMslStmts_fuel_mono O mm ir.toCfg env false fuel fuel' _ _ st fl hle h1
    simp only [h2, hrun]
  | outOfFuel => simp [h1] at hrun
  | err msg => simp [h1] at hrun

theorem evalMslProgram_deterministic (O : ExtOracle) (mm : MathMode) (ir : IrModule)
    (prog : MslProgram) (env : RuntimeEnv) (fuel : Nat) (obs1 obs2 : FinalObs)
    (h1 : evalMslProgram O mm ir prog env fuel = .done obs1)
    (h2 : evalMslProgram O mm ir prog env fuel = .done obs2) : obs1 = obs2 := by
  rw [h1] at h2
  injection h2

end Dxmt9MslValidator
