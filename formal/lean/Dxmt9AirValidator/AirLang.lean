import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang

/-!
# Certified AIR Validator — `AirLang` Operational Semantics (`F-SHADER-3.1`)

Complete closed ADT mirroring `dxmt9::air::detail::AirLlvmBuilder` (all 17 LLVM
opcodes emitted by `dxmt9_shader_air_{emitter,ops}.cpp`) with an independent
fuel-bounded operational semantics `evalAir`.
-/

namespace Dxmt9AirValidator

/-- Constant table entry in `AirLlvmBuilder`. -/
inductive AirConst where
  | cNull
  | cUndef (lanes : Nat)
  | cInt (w : UInt32) (isBool : Bool)
  | cF32 (bits : F32Bits)
  | cF16 (bits : F16Bits)
  | cAgg (elemConstIds : List Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

/-- Abstract pointer tags mirroring the disjoint address spaces of AIR emission. -/
inductive AirPtr where
  | scratch (scratchId elemIdx : Nat) (isBase : Bool)
  | constBuf (offset : UInt32) (isScalar : Bool)
  | constBank (bankIdx : Nat) (offset : UInt32) (isScalar : Bool)
  | runtimeUniform (src : RuntimeUniformSource) (f4Idx : Nat)
  | rawStream (stream : Nat) (byteOff : UInt32)
  | funcConst (fcId : FunctionConstantId)
  | texture (samplerIdx : Nat) (isDepth isShadow isHalf : Bool) (texType : TexType)
  | sampler (samplerIdx : Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

/-- Parameter role descriptor exported from `AirEmitState::setupAndDeclare`. -/
inductive AirParamRole where
  | input (inputId kindTag lanes : Nat) (d3dType : Option Nat)
  | tileColor (slot : Nat)
  | rawStream (stream : Nat)
  | vertexId
  | instanceId
  | constBuf
  | constBank (bankIdx : Nat)
  | runtimeUniform (src : RuntimeUniformSource)
  | texture (samplerIdx : Nat) (isDepth isShadow isHalf : Bool) (texType : TexType)
  | sampler (samplerIdx : Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

/-- All 17 LLVM bitcode instruction kinds emitted by `AirLlvmBuilder`. -/
inductive AirOp where
  | binop (opCode : Nat) (lhs rhs : Nat) (fastMathFlags : Nat)
  | cast (src : Nat) (castOp : Nat) (dstScalar : Nat) (dstLanes : Nat)
  | extractElt (vec idx : Nat)
  | insertElt (vec elem idx : Nat)
  | shuffleVec (v1 v2 maskValId : Nat)
  | ret (aggValId : Nat)
  | br (targetEmitBb : Nat)
  | condBr (condValId thenEmitBb elseEmitBb : Nat)
  | phi (incoming : List (Nat × Nat)) -- (valId, predEmitBb)
  | alloca (scratchId count : Nat)
  | load (ptrValId : Nat) (isScalar : Bool) (scalarTag : Nat) -- 0=f32, 1=i32, 2=f16, 3=i8, 4=i16
  | extractVal (aggValId fieldIdx : Nat)
  | insertVal (aggValId elemValId fieldIdx : Nat)
  | cmp2 (lhs rhs : Nat) (predCode : Nat)
  | vselect (trueVal falseVal condVal : Nat)
  | call (fnName : String) (args : List Nat) (producesVal : Bool)
  | gep (basePtr : Nat) (idxVal : Nat) (isByteGep isAllocaElemGep : Bool)
  | store (ptrValId valId : Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

structure AirInst where
  result : Option Nat
  op : AirOp
  deriving DecidableEq, Repr, BEq, Inhabited

structure AirModule where
  isVs : Bool := false
  numGlobals : Nat
  numFunctions : Nat
  globals : Array (Option FunctionConstantId)
  constants : Array AirConst
  params : Array AirParamRole
  outFieldCount : Nat
  blocks : Array (List AirInst)
  deriving DecidableEq, Repr, BEq, Inhabited

def setAggField (fs : List VecVal) (fIdx : Nat) (v : VecVal) : List VecVal :=
  let padded := if fIdx < fs.length then fs else fs ++ List.replicate (fIdx + 1 - fs.length) []
  padded.set fIdx v

inductive AirVal where
  | vec (v : VecVal)
  | agg (fields : List VecVal)
  | ptr (p : AirPtr)
  deriving DecidableEq, Repr, BEq, Inhabited

def AirVal.asVec : AirVal → VecVal
  | .vec v => v
  | _ => []

def AirVal.asAgg : AirVal → List VecVal
  | .agg fs => fs
  | _ => []

def AirVal.asPtr : AirVal → Option AirPtr
  | .ptr p => some p
  | _ => none

def evalAirConst (consts : Array AirConst) : Nat → Nat → VecVal
  | 0, _ => []
  | fuel + 1, cIdx =>
    match consts[cIdx]? with
    | none => []
    | some .cNull => [.vI32 0]
    | some (.cUndef lanes) => List.replicate (max 1 lanes) .vUndef
    | some (.cInt w isBool) => if isBool then [.vBool (w != 0)] else [.vI32 w]
    | some (.cF32 b) => [.vF32 b]
    | some (.cF16 b) => [.vF16 b]
    | some (.cAgg elems) =>
      elems.flatMap (evalAirConst consts fuel)

def evalAirParam (env : RuntimeEnv) : AirParamRole → AirVal
  | .input iid _ _ _ => .vec (env.inputVal iid)
  | .tileColor slot => .vec (env.tileColor slot)
  | .rawStream s => .ptr (.rawStream s 0)
  | .vertexId => .vec [.vI32 env.vertexId]
  | .instanceId => .vec [.vI32 env.instanceId]
  | .constBuf => .ptr (.constBuf 0 false)
  | .constBank bi => .ptr (.constBank bi 0 false)
  | .runtimeUniform src => .ptr (.runtimeUniform src 0)
  | .texture idx d sh hf tt => .ptr (.texture idx d sh hf tt)
  | .sampler idx => .ptr (.sampler idx)

def evalAirBinopCode (O : ExtOracle) (opCode : Nat) (fm arcpOnly : Bool) (a b : SVal) : SVal :=
  match opCode, a, b with
  | 0, .vF32 x, .vF32 y => .vF32 (O.fbin .add fm x y)
  | 1, .vF32 x, .vF32 y => .vF32 (O.fbin .sub fm x y)
  | 2, .vF32 x, .vF32 y => .vF32 (O.fbin .mul fm x y)
  | 0, .vF16 x, .vF16 y => .vF16 (O.fbin16 .add fm x y)
  | 1, .vF16 x, .vF16 y => .vF16 (O.fbin16 .sub fm x y)
  | 2, .vF16 x, .vF16 y => .vF16 (O.fbin16 .mul fm x y)
  | 4, .vF32 x, .vF32 y => .vF32 (if arcpOnly then O.fdivArcp x y else O.fbin .div fm x y)
  | 0, .vI32 x, .vI32 y => .vI32 (x + y)
  | 1, .vI32 x, .vI32 y => .vI32 (x - y)
  | 2, .vI32 x, .vI32 y => .vI32 (x * y)
  | 3, .vI32 x, .vI32 y => .vI32 (if y == 0 then 0 else x / y)
  | 7, .vI32 x, .vI32 y => .vI32 (x <<< (y &&& 31))
  | 8, .vI32 x, .vI32 y => .vI32 (x >>> (y &&& 31))
  | 9, .vI32 x, .vI32 y => .vI32 (evalAshr32 x y)
  | 10, .vI32 x, .vI32 y => .vI32 (x &&& y)
  | 11, .vI32 x, .vI32 y => .vI32 (x ||| y)
  | 12, .vI32 x, .vI32 y => .vI32 (x ^^^ y)
  | 10, .vBool x, .vBool y => .vBool (x && y)
  | 11, .vBool x, .vBool y => .vBool (x || y)
  | 12, .vBool x, .vBool y => .vBool (xor x y)
  | _, _, _ => .vUndef

def evalAirCmp2 (O : ExtOracle) (predCode : Nat) (a b : SVal) : SVal :=
  match FcmpPred.ofCode? predCode, IcmpPred.ofCode? predCode, a, b with
  | some fp, _, .vF32 x, .vF32 y => .vBool (O.fcmp fp x y)
  | some fp, _, .vF16 x, .vF16 y => .vBool (O.fcmp16 fp x y)
  | _, some ip, .vI32 x, .vI32 y => .vBool (evalIcmp ip x y)
  | _, _, _, _ => .vUndef

def evalAirCast (O : ExtOracle) (castOp : Nat) (dstScalar : Nat) (s : SVal) : SVal :=
  match CastOp.ofCode? castOp, s with
  | some .fpToSi, .vF32 x => .vI32 (O.fpToSi x)
  | some .uiToFp, .vI32 w => .vF32 (O.uiToFp w)
  | some .siToFp, .vI32 w => .vF32 (O.siToFp w)
  | some .fpTrunc, .vF32 x => .vF16 (O.fpTrunc x)
  | some .fpExt, .vF16 x => .vF32 (O.fpExt x)
  | some .bitcast, other =>
    if dstScalar == 2 || dstScalar == 3 then svalBitcastToI32 other
    else if dstScalar == 5 then svalBitcastToF32 other
    else other
  | some _, _ => .vUndef
  | none, other => other

def evalAirCall (O : ExtOracle) (fnName : String) (args : List AirVal) : Option AirVal :=
  if fnName == "air.discard_fragment" then
    none
  else if fnName.startsWith "air.fabs" then
    if fnName.endsWith "f16" then
      some (.vec ((args.getD 0 (.vec [])).asVec.map fun s =>
        match s with | .vF16 x => .vF16 (O.fabs16 x) | _ => .vUndef))
    else
      some (.vec ((args.getD 0 (.vec [])).asVec.map fun s =>
        match s with | .vF32 x => .vF32 (O.fabs x) | _ => .vUndef))
  else if fnName.startsWith "air.fast_rsqrt" then
    some (.vec ((args.getD 0 (.vec [])).asVec.map fun s => match s with | .vF32 x => .vF32 (O.frsq x) | _ => .vUndef))
  else if fnName.startsWith "air.fast_sqrt" then
    some (.vec ((args.getD 0 (.vec [])).asVec.map fun s => match s with | .vF32 x => .vF32 (O.fsqrt x) | _ => .vUndef))
  else if fnName.startsWith "air.fast_exp2" then
    some (.vec ((args.getD 0 (.vec [])).asVec.map fun s => match s with | .vF32 x => .vF32 (O.fexp2 x) | _ => .vUndef))
  else if fnName.startsWith "air.fast_log2" then
    some (.vec ((args.getD 0 (.vec [])).asVec.map fun s => match s with | .vF32 x => .vF32 (O.flog2 x) | _ => .vUndef))
  else if fnName.startsWith "air.fast_fract" then
    some (.vec ((args.getD 0 (.vec [])).asVec.map fun s => match s with | .vF32 x => .vF32 (O.ffrc x) | _ => .vUndef))
  else if fnName.startsWith "air.fast_sin" then
    some (.vec ((args.getD 0 (.vec [])).asVec.map fun s => match s with | .vF32 x => .vF32 (O.fsin x) | _ => .vUndef))
  else if fnName.startsWith "air.fast_cos" then
    some (.vec ((args.getD 0 (.vec [])).asVec.map fun s => match s with | .vF32 x => .vF32 (O.fcos x) | _ => .vUndef))
  else if fnName.startsWith "air.fast_floor" then
    some (.vec ((args.getD 0 (.vec [])).asVec.map fun s => match s with | .vF32 x => .vF32 (O.ffloor x) | _ => .vUndef))
  else if fnName.startsWith "air.fast_round" then
    some (.vec ((args.getD 0 (.vec [])).asVec.map fun s => match s with | .vF32 x => .vF32 (O.fround x) | _ => .vUndef))
  else if fnName.startsWith "air.saturate" then
    if fnName.endsWith "f16" then
      some (.vec ((args.getD 0 (.vec [])).asVec.map fun s =>
        match s with | .vF16 x => .vF16 (O.fsat16 x) | _ => .vUndef))
    else
      some (.vec ((args.getD 0 (.vec [])).asVec.map fun s =>
        match s with | .vF32 x => .vF32 (O.fsat x) | _ => .vUndef))
  else if fnName.startsWith "air.dfdx" then
    some (.vec ((args.getD 0 (.vec [])).asVec.map fun s => match s with | .vF32 x => .vF32 (O.fddx x) | _ => .vUndef))
  else if fnName.startsWith "air.dfdy" then
    some (.vec ((args.getD 0 (.vec [])).asVec.map fun s => match s with | .vF32 x => .vF32 (O.fddy x) | _ => .vUndef))
  else if fnName.startsWith "air.fast_fmin" then
    let av := (args.getD 0 (.vec [])).asVec
    let bv := (args.getD 1 (.vec [])).asVec
    if fnName.endsWith "f16" then
      some (.vec (List.zipWith (fun x y =>
        match x, y with | .vF16 a, .vF16 b => .vF16 (O.fmin16 a b) | _, _ => .vUndef) av bv))
    else
      some (.vec (List.zipWith (fun x y =>
        match x, y with | .vF32 a, .vF32 b => .vF32 (O.fmin a b) | _, _ => .vUndef) av bv))
  else if fnName.startsWith "air.fast_fmax" then
    let av := (args.getD 0 (.vec [])).asVec
    let bv := (args.getD 1 (.vec [])).asVec
    if fnName.endsWith "f16" then
      some (.vec (List.zipWith (fun x y =>
        match x, y with | .vF16 a, .vF16 b => .vF16 (O.fmax16 a b) | _, _ => .vUndef) av bv))
    else
      some (.vec (List.zipWith (fun x y =>
        match x, y with | .vF32 a, .vF32 b => .vF32 (O.fmax a b) | _, _ => .vUndef) av bv))
  else if fnName.startsWith "air.fma" then
    let av := (args.getD 0 (.vec [])).asVec
    let bv := (args.getD 1 (.vec [])).asVec
    let cv := (args.getD 2 (.vec [])).asVec
    if fnName.endsWith "f16" then
      some (.vec (zipWith3 (fun x y z =>
        match x, y, z with | .vF16 a, .vF16 b, .vF16 c => .vF16 (O.fma16 a b c) | _, _, _ => .vUndef) av bv cv))
    else
      some (.vec (zipWith3 (fun x y z =>
        match x, y, z with | .vF32 a, .vF32 b, .vF32 c => .vF32 (O.fma a b c) | _, _, _ => .vUndef) av bv cv))
  else if fnName == "air.dot.v2f32" || fnName == "air.dot.v2f16" then
    let a := (args.getD 0 (.vec [])).asVec
    let b := (args.getD 1 (.vec [])).asVec
    some (.vec [evalFdot2S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (b.getD 0 .vUndef) (b.getD 1 .vUndef)])
  else if fnName == "air.dot.v3f32" || fnName == "air.dot.v3f16" then
    let a := (args.getD 0 (.vec [])).asVec
    let b := (args.getD 1 (.vec [])).asVec
    some (.vec [evalFdot3S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (a.getD 2 .vUndef)
                             (b.getD 0 .vUndef) (b.getD 1 .vUndef) (b.getD 2 .vUndef)])
  else if fnName == "air.dot.v4f32" || fnName == "air.dot.v4f16" then
    let a := (args.getD 0 (.vec [])).asVec
    let b := (args.getD 1 (.vec [])).asVec
    some (.vec [evalFdot4S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (a.getD 2 .vUndef) (a.getD 3 .vUndef)
                             (b.getD 0 .vUndef) (b.getD 1 .vUndef) (b.getD 2 .vUndef) (b.getD 3 .vUndef)])
  else if fnName.startsWith "air.get_width_" then
    match (args.getD 0 (.vec [])).asPtr with
    | some (.texture idx isD _ _ _) => some (.vec [.vI32 (O.texWidth idx isD)])
    | _ => some (.vec [.vI32 0])
  else if fnName.startsWith "air.get_height_" then
    match (args.getD 0 (.vec [])).asPtr with
    | some (.texture idx isD _ _ _) => some (.vec [.vI32 (O.texHeight idx isD)])
    | _ => some (.vec [.vI32 0])
  else if fnName.startsWith "air.sample_" || fnName.startsWith "air.gather_" then
    match (args.getD 0 (.vec [])).asPtr with
    | some (.texture idx isD isSh isHf tt) =>
      let res :=
        if fnName.startsWith "air.gather_" then
          let coord := (args.getD (if isD then 3 else 2) (.vec [])).asVec
          O.sampleTex { samplerIdx := idx, kind := .fetch4, texType := tt, isDepth := isD, isShadow := false, isHalf := false, coord := coord, biasOrLod := none, ddx := none, ddy := none }
        else if isSh then
          let coord := (args.getD 3 (.vec [])).asVec
          let ref := (args.getD 4 (.vec [])).asVec.getD 0 .vUndef
          let isLod := scalarBool (args.getD 7 (.vec [])).asVec 0
          let lodVal := (args.getD 8 (.vec [])).asVec.getD 0 .vUndef
          [(O.sampleTex { samplerIdx := idx, kind := if isLod then .lod else .plain, texType := tt, isDepth := true, isShadow := true, isHalf := false, coord := coord, biasOrLod := some lodVal, ddx := none, ddy := none, shadowRef := some ref }).getD 0 .vUndef]
        else if (fnName.splitOn "_grad").length > 1 then
          let cIdx := if isD then 3 else 2
          let coord := (args.getD cIdx (.vec [])).asVec
          let ddx := (args.getD (cIdx + 1) (.vec [])).asVec
          let ddy := (args.getD (cIdx + 2) (.vec [])).asVec
          let raw := O.sampleTex { samplerIdx := idx, kind := .grad, texType := tt, isDepth := isD, isShadow := false, isHalf := if isD then false else isHf, coord := coord, biasOrLod := none, ddx := some ddx, ddy := some ddy }
          if isD then [raw.getD 0 .vUndef] else raw
        else
          let cIdx := if isD then 3 else 2
          let coord := (args.getD cIdx (.vec [])).asVec
          let isLodIdx := if tt == TexType.cube then 3 else (if isD then 6 else 5)
          let isLod := scalarBool (args.getD isLodIdx (.vec [])).asVec 0
          let lodVal := (args.getD (isLodIdx + 1) (.vec [])).asVec.getD 0 .vUndef
          let raw := O.sampleTex { samplerIdx := idx, kind := if isLod then .lod else .plain, texType := tt, isDepth := isD, isShadow := false, isHalf := if isD then false else isHf, coord := coord, biasOrLod := some lodVal, ddx := none, ddy := none }
          if isD then [raw.getD 0 .vUndef] else raw
      some (.agg [res])
    | _ => some (.agg [[.vF32 bitsZeroF32]])
  else
    some (.vec [.vUndef])

structure AirExecState where
  vals : Nat → AirVal
  scratches : Nat → Nat → VecVal
  discarded : Bool

def setAirVal (f : Nat → AirVal) (k : Nat) (v : AirVal) : Nat → AirVal :=
  fun i => if i == k then v else f i

def initAirState (air : AirModule) (env : RuntimeEnv) : AirExecState :=
  let constBase := air.numGlobals + air.numFunctions
  let paramBase := constBase + air.constants.size
  { vals := fun id =>
      if id < air.numGlobals then
        match air.globals[id]? with
        | some (some fcId) => .ptr (.funcConst fcId)
        | _ => .vec [.vUndef]
      else if id ≥ constBase && id < paramBase then
        .vec (evalAirConst air.constants 4 (id - constBase))
      else if id ≥ paramBase && id < paramBase + air.params.size then
        match air.params[id - paramBase]? with
        | some role => evalAirParam env role
        | none => .vec [.vUndef]
      else
        .vec [.vUndef]
    scratches := fun _ _ => [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32]
    discarded := false }

inductive AirTermResult where
  | cont (st : AirExecState)
  | jumped (st : AirExecState) (targetBb : Nat)
  | returned (st : AirExecState) (agg : List VecVal)

def evalAirInst (O : ExtOracle) (_mm : MathMode) (isVs : Bool) (env : RuntimeEnv)
    (prevEmitBb : Nat) (st : AirExecState) (inst : AirInst) : AirTermResult :=
  let bind (v : AirVal) : AirExecState :=
    match inst.result with
    | some rid => { st with vals := setAirVal st.vals rid v }
    | none => st
  match inst.op with
  | .binop code lhs rhs fmf =>
    let fm := (fmf != 0)
    let arcpOnly := (fmf == 16)
    let av := (st.vals lhs).asVec; let bv := (st.vals rhs).asVec
    .cont (bind (.vec (List.zipWith (fun x y => evalAirBinopCode O code fm arcpOnly x y) av bv)))
  | .cast src castOp dstScalar _ =>
    match st.vals src with
    | .ptr p => .cont (bind (.ptr p))
    | .vec sv => .cont (bind (.vec (sv.map (evalAirCast O castOp dstScalar))))
    | .agg fs => .cont (bind (.agg fs))
  | .extractElt vec idx =>
    let i := (scalarI32 (st.vals idx).asVec 0).toNat
    .cont (bind (.vec [(st.vals vec).asVec.getD i .vUndef]))
  | .insertElt vec elem idx =>
    let vv := (st.vals vec).asVec
    let el := (st.vals elem).asVec.getD 0 .vUndef
    let i := (scalarI32 (st.vals idx).asVec 0).toNat
    .cont (bind (.vec (vv.set i el)))
  | .shuffleVec v1 v2 maskId =>
    let a := (st.vals v1).asVec
    let b := (st.vals v2).asVec
    let m := (st.vals maskId).asVec
    let combined := a ++ b
    .cont (bind (.vec (m.map fun s => match s with
      | .vI32 w => combined.getD w.toNat .vUndef
      | _ => .vUndef)))
  | .ret aggId =>
    .returned st (st.vals aggId).asAgg
  | .br tgt => .jumped st tgt
  | .condBr condId tBb eBb =>
    .jumped st (if scalarBool (st.vals condId).asVec 0 then tBb else eBb)
  | .phi incoming =>
    match incoming.find? (fun e => e.2 == prevEmitBb) with
    | some (valId, _) => .cont (bind (st.vals valId))
    | none => .cont st
  | .alloca sid _ =>
    .cont (bind (.ptr (.scratch sid 0 false)))
  | .load ptrId isScalar scalarTag =>
    match (st.vals ptrId).asPtr with
    | some (.scratch sid idx _) => .cont (bind (.vec (st.scratches sid idx)))
    | some (.constBuf off isSc) =>
      if isSc || isScalar then
        let f4 := env.constFloat (off.toNat / 4)
        .cont (bind (.vec [f4.getD (off.toNat % 4) .vUndef]))
      else
        .cont (bind (.vec (env.constFloat off.toNat)))
    | some (.constBank bi off isSc) =>
      let reg := (directBankBaseReg isVs (UInt32.ofNat bi)).toNat + (if isSc || isScalar then off.toNat / 4 else off.toNat)
      if isSc || isScalar then
        let f4 := env.constFloat reg
        .cont (bind (.vec [f4.getD (off.toNat % 4) .vUndef]))
      else
        .cont (bind (.vec (env.constFloat reg)))
    | some (.runtimeUniform src f4Idx) =>
      .cont (bind (.vec (env.runtimeUniform src f4Idx)))
    | some (.funcConst fcId) =>
      .cont (bind (.vec [.vI32 (env.funcConst fcId)]))
    | some (.rawStream s byteOff) =>
      .cont (bind (.vec [env.vertexStreamLoad s byteOff scalarTag]))
    | _ => .cont (bind (.vec (if isScalar then [.vUndef] else [.vUndef, .vUndef, .vUndef, .vUndef])))
  | .extractVal aggId fIdx =>
    .cont (bind (.vec ((st.vals aggId).asAgg.getD fIdx [])))
  | .insertVal aggId elemId fIdx =>
    let fs := match st.vals aggId with | .agg l => l | _ => []
    .cont (bind (.agg (setAggField fs fIdx (st.vals elemId).asVec)))
  | .cmp2 lhs rhs predCode =>
    let av := (st.vals lhs).asVec; let bv := (st.vals rhs).asVec
    .cont (bind (.vec (List.zipWith (evalAirCmp2 O predCode) av bv)))
  | .vselect tv fv cv =>
    let c := (st.vals cv).asVec
    if c.length == 1 then
      match c.getD 0 .vUndef with
      | .vBool true => .cont (bind (st.vals tv))
      | .vBool false => .cont (bind (st.vals fv))
      | _ =>
        match st.vals tv with
        | .vec t => .cont (bind (.vec (List.replicate t.length .vUndef)))
        | _ => .cont (bind (.vec []))
    else
      let t := (st.vals tv).asVec; let f := (st.vals fv).asVec
      .cont (bind (.vec (zipWith3 (fun cv tv fv => match cv with | .vBool b => if b then tv else fv | _ => .vUndef) c t f)))
  | .call fnName argIds producesVal =>
    if fnName == "air.discard_fragment" then
      .cont { st with discarded := true }
    else
      let args := argIds.map st.vals
      match evalAirCall O fnName args with
      | some res => if producesVal then .cont (bind res) else .cont st
      | none => .cont { st with discarded := true }
  | .gep basePtr idxVal isByte _ =>
    match (st.vals idxVal).asVec.getD 0 .vUndef, (st.vals basePtr).asPtr with
    | .vI32 off, some (.scratch sid _ _) => .cont (bind (.ptr (.scratch sid off.toNat false)))
    | .vI32 off, some (.constBuf base isSc) => .cont (bind (.ptr (.constBuf (base + off) isSc)))
    | .vI32 off, some (.constBank bi base isSc) => .cont (bind (.ptr (.constBank bi (base + off) isSc)))
    | .vI32 off, some (.runtimeUniform src base) => .cont (bind (.ptr (.runtimeUniform src (base + off.toNat))))
    | .vI32 off, some (.rawStream s base) =>
      let _ := isByte
      .cont (bind (.ptr (.rawStream s (base + off))))
    | _, some (.scratch _ _ _) | _, some (.constBuf _ _) | _, some (.constBank _ _ _)
    | _, some (.runtimeUniform _ _) | _, some (.rawStream _ _) => .cont (bind (.vec []))
    | _, some p => .cont (bind (.ptr p))
    | _, none => .cont (bind (.vec []))
  | .store ptrId valId =>
    match (st.vals ptrId).asPtr with
    | some (.scratch sid idx _) =>
      .cont { st with scratches := setScratch st.scratches sid idx (st.vals valId).asVec }
    | _ => .cont st

def evalAirBlock (O : ExtOracle) (mm : MathMode) (isVs : Bool) (env : RuntimeEnv)
    (prevEmitBb : Nat) : AirExecState → List AirInst → AirTermResult
  | st, [] => .cont st
  | st, i :: rest =>
    match evalAirInst O mm isVs env prevEmitBb st i with
    | .cont st' => evalAirBlock O mm isVs env prevEmitBb st' rest
    | other => other

def aggToOutputs (outFieldCount : Nat) (fields : List VecVal) : List (Nat × VecVal) :=
  (List.range outFieldCount).map fun i => (i, fields.getD i [])

/-- Fuel-bounded operational semantics for `AirModule` (1 fuel per block step). -/
def evalAirFrom (O : ExtOracle) (mm : MathMode) (air : AirModule) (env : RuntimeEnv) :
    Nat → Nat → Nat → AirExecState → EvalResult
  | 0, _, _, _ => .outOfFuel
  | fuel + 1, curBb, prevBb, st =>
    match air.blocks[curBb]? with
    | none => .err "missing air block"
    | some insts =>
      match evalAirBlock O mm air.isVs env prevBb st insts with
      | .returned st' agg =>
        .done { outputs := aggToOutputs air.outFieldCount agg, discarded := st'.discarded }
      | .jumped st' nextBb =>
        evalAirFrom O mm air env fuel nextBb curBb st'
      | .cont _ => .err "air block missing terminator"

def evalAir (O : ExtOracle) (mm : MathMode) (air : AirModule) (env : RuntimeEnv)
    (fuel : Nat) : EvalResult :=
  evalAirFrom O mm air env fuel 0 0 (initAirState air env)

theorem evalAirFrom_fuel_mono (O : ExtOracle) (mm : MathMode) (air : AirModule) (env : RuntimeEnv) :
    ∀ (fuel fuel' curBb prevBb : Nat) (st : AirExecState) (obs : FinalObs),
      fuel ≤ fuel' →
      evalAirFrom O mm air env fuel curBb prevBb st = .done obs →
      evalAirFrom O mm air env fuel' curBb prevBb st = .done obs := by
  intro fuel
  induction fuel with
  | zero =>
    intro _ _ _ _ _ _ h
    cases h
  | succ k ih =>
    intro fuel' curBb prevBb st obs hle hrun
    cases fuel' with
    | zero => omega
    | succ k' =>
      unfold evalAirFrom at hrun ⊢
      cases hb : air.blocks[curBb]? with
      | none => simp [hb] at hrun
      | some insts =>
        simp only [hb] at hrun ⊢
        cases ht : evalAirBlock O mm air.isVs env prevBb st insts with
        | returned st' agg =>
          simp only [ht] at hrun ⊢
          exact hrun
        | jumped st' nextBb =>
          simp only [ht] at hrun ⊢
          exact ih k' nextBb curBb st' obs (by omega) hrun
        | cont _ =>
          simp only [ht] at hrun
          cases hrun

theorem evalAir_fuel_mono (O : ExtOracle) (mm : MathMode) (air : AirModule) (env : RuntimeEnv)
    (fuel fuel' : Nat) (obs : FinalObs)
    (hle : fuel ≤ fuel') (hrun : evalAir O mm air env fuel = .done obs) :
    evalAir O mm air env fuel' = .done obs :=
  evalAirFrom_fuel_mono O mm air env fuel fuel' 0 0 (initAirState air env) obs hle hrun

theorem evalAir_deterministic (O : ExtOracle) (mm : MathMode) (air : AirModule) (env : RuntimeEnv)
    (fuel : Nat) (obs1 obs2 : FinalObs)
    (h1 : evalAir O mm air env fuel = .done obs1)
    (h2 : evalAir O mm air env fuel = .done obs2) : obs1 = obs2 := by
  rw [h1] at h2
  injection h2

end Dxmt9AirValidator
