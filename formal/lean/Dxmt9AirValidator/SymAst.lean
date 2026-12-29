import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.AirLang
import Dxmt9AirValidator.Narrowing

/-!
# Certified AIR Validator — Compact Symbolic AST & Smart Constructors (`F-SHADER-3.1`)

Factors leaf, unary, binary, ternary, and sample tags into flat non-recursive
enums so `SymS` has only 11 constructors (`DecidableEq`, `Repr`, `BEq`, and
`Inhabited` derive instantaneously without heartbeat pressure). Scratch writes
use a versioned chronological log (`scratchLog`) avoiding mutual recursion.
-/

namespace Dxmt9AirValidator

inductive SymLeaf where
  | undef
  | bool (b : Bool)
  | i32 (w : UInt32)
  | f32 (bits : F32Bits)
  | f16 (bits : F16Bits)
  | var (irValId lane : Nat)
  | input (inputId lane : Nat)
  | tileColor (slot lane : Nat)
  | vertexId
  | instanceId
  | funcConst (fcId : FunctionConstantId)
  | constInt (idx lane : Nat)
  | runtimeUniform (src : RuntimeUniformSource) (f4Idx lane : Nat)
  | texWidth (samplerIdx : Nat) (isDepth : Bool)
  | texHeight (samplerIdx : Nat) (isDepth : Bool)
  deriving DecidableEq, Repr, BEq, Inhabited

inductive SymUnaryOp where
  | fneg | fabs | fsqrt | frsq | fexp2 | flog2 | fexp | ffrc
  | fsin | fcos | ffloor | fround | fsat | fddx | fddy
  | fneg16 | fabs16 | fsat16
  | rcpStrict | rsqStrict | log2Strict | sgn | fpTrunc | fpExt | fpToSi | siToFp | uiToFp
  | bitcastToI32 | bitcastToF32 | bNot
  deriving DecidableEq, Repr, BEq, Inhabited

inductive SymBinaryOp where
  | fbin (op : FloatBinOp) (fm : Bool)
  | fbin16 (op : FloatBinOp) (fm : Bool)
  | fdivArcp
  | fmin | fmax | pow | slt | sge
  | fmin16 | fmax16 | slt16 | sge16
  | fcmp (pred : FcmpPred)
  | fcmp16 (pred : FcmpPred)
  | ibin (op : IntBinOp)
  | icmp (pred : IcmpPred)
  | bAnd | bOr | bXor
  deriving DecidableEq, Repr, BEq, Inhabited

inductive SymTernaryOp where
  | fma | lrp | cmp | cnd | select
  | fma16 | lrp16 | cmp16 | cnd16
  deriving DecidableEq, Repr, BEq, Inhabited

structure SampleMeta where
  samplerIdx : Nat
  kind : SampleKind
  texType : TexType
  isDepth : Bool
  isShadow : Bool
  isHalf : Bool
  lane : Nat
  deriving DecidableEq, Repr, BEq, Inhabited

/-- Compact 11-constructor symbolic scalar AST with zero nested `Option`/`List`
    recursion so `DecidableEq`, `Repr`, `BEq`, and `Inhabited` derive instantly. -/
inductive SymS where
  | leaf (l : SymLeaf)
  | un (op : SymUnaryOp) (a : SymS)
  | bin (op : SymBinaryOp) (a b : SymS)
  | tri (op : SymTernaryOp) (a b c : SymS)
  | dot2 (a0 a1 b0 b1 : SymS)
  | dot3 (a0 a1 a2 b0 b1 b2 : SymS)
  | dot4 (a0 a1 a2 a3 b0 b1 b2 b3 : SymS)
  | constFloat (idxExpr : SymS) (lane : Nat)
  | rawStreamLoad (stream : Nat) (byteOff : SymS) (scalarTag : Nat)
  | scratchLoad (sid ver : Nat) (idxExpr : SymS) (lane : Nat)
  | sample (sm : SampleMeta)
      (c0 c1 c2 c3 : SymS) (cLen : Nat)
      (bias : SymS) (hasBias : Bool)
      (shadowRef : SymS) (hasShadowRef : Bool)
      (dx0 dx1 dx2 dy0 dy1 dy2 : SymS) (dLen : Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

abbrev SymV := List SymS

/-- Chronological scratch-memory write record `(scratchId, idx, v0, v1, v2, v3)`. -/
structure ScratchWrite where
  sid : Nat
  idx : SymS
  v0 : SymS
  v1 : SymS
  v2 : SymS
  v3 : SymS
  deriving DecidableEq, Repr, BEq, Inhabited

inductive SymPtr where
  | scratch (scratchId : Nat) (idxExpr : SymS)
  | constBuf (offExpr : SymS) (isScalar : Bool)
  | constBank (bankIdx : Nat) (offExpr : SymS) (isScalar : Bool)
  | constBankChain (bankExpr : SymS) (nextBank : Nat)
  | constBankDyn (idxExpr localExpr bankExpr : SymS)
  | runtimeUniform (src : RuntimeUniformSource) (f4Idx : Nat)
  | rawStream (stream : Nat) (byteOff : SymS)
  | funcConst (fcId : FunctionConstantId)
  | texture (samplerIdx : Nat) (isDepth isShadow isHalf : Bool) (texType : TexType)
  | sampler (samplerIdx : Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

inductive SymVal where
  | vec (v : SymV)
  | agg (fields : List SymV)
  | ptr (p : SymPtr)
  deriving DecidableEq, Repr, BEq, Inhabited

def SymVal.asVec : SymVal → SymV
  | .vec v => v
  | _ => []

def SymVal.asAgg : SymVal → List SymV
  | .agg fs => fs
  | _ => []

def SymVal.asPtr : SymVal → Option SymPtr
  | .ptr p => some p
  | _ => none

-- Shorthand constructors keeping `SymExec.lean` readable.
abbrev sUndef : SymS := .leaf .undef
abbrev sBool (b : Bool) : SymS := .leaf (.bool b)
abbrev sI32 (w : UInt32) : SymS := .leaf (.i32 w)
abbrev sF32 (b : F32Bits) : SymS := .leaf (.f32 b)
abbrev sF16 (b : F16Bits) : SymS := .leaf (.f16 b)

/-- Total static scalar-kind inference so `AirOp.binop` dispatches float/int/bool
    identically without untrusted hints. -/
def SymS.inferScalar : SymS → Option ScalarType
  | .leaf (.bool _) => some .bool
  | .leaf (.i32 _) | .leaf .vertexId | .leaf .instanceId | .leaf (.funcConst _)
  | .leaf (.texWidth _ _) | .leaf (.texHeight _ _) | .leaf (.constInt _ _) => some .int32
  | .leaf (.f32 _) | .leaf (.input _ _) | .leaf (.tileColor _ _)
  | .leaf (.runtimeUniform _ _ _) => some .float32
  | .leaf (.f16 _) => some .float16
  | .leaf _ => none
  | .un .bNot _ => some .bool
  | .un .fpToSi _ | .un .bitcastToI32 _ => some .int32
  | .un .fpTrunc _ | .un .fneg16 _ | .un .fabs16 _ | .un .fsat16 _ => some .float16
  | .un .bitcastToF32 _ => some .float32
  | .un _ _ => some .float32
  | .bin (.fcmp _) _ _ | .bin (.fcmp16 _) _ _ | .bin (.icmp _) _ _ | .bin .bAnd _ _ | .bin .bOr _ _
  | .bin .bXor _ _ => some .bool
  | .bin (.ibin _) _ _ => some .int32
  | .bin (.fbin16 _ _) _ _ | .bin .fmin16 _ _ | .bin .fmax16 _ _ | .bin .slt16 _ _ | .bin .sge16 _ _ =>
    some .float16
  | .bin _ _ _ => some .float32
  | .tri .select _ t f | .tri .cmp16 _ t f | .tri .cnd16 _ t f =>
    match t.inferScalar with
    | some k => some k
    | none => f.inferScalar
  | .tri .fma16 _ _ _ | .tri .lrp16 _ _ _ => some .float16
  | .tri _ _ _ _ => some .float32
  | .dot2 a0 _ _ _ => if a0.inferScalar == some .float16 then some .float16 else some .float32
  | .dot3 a0 _ _ _ _ _ => if a0.inferScalar == some .float16 then some .float16 else some .float32
  | .dot4 a0 _ _ _ _ _ _ _ => if a0.inferScalar == some .float16 then some .float16 else some .float32
  | .constFloat .. | .scratchLoad .. => some .float32
  | .sample m .. =>
    if m.isHalf && !m.isDepth && !m.isShadow then some .float16 else some .float32
  | .rawStreamLoad _ _ tag =>
    if tag == 0 then some .float32
    else if tag == 2 then some .float16
    else some .int32

def packOptVec4 (a b c d : Option SymS) : List SymS :=
  [a, b, c, d].filterMap id

def packOptVec3 (a b c : Option SymS) : Option (List SymS) :=
  match a, b, c with
  | none, none, none => none
  | _, _, _ => some ([a, b, c].filterMap id)

def mkSampleSym (sid : Nat) (kind : SampleKind) (tt : TexType)
    (isDepth isShadow isHalf : Bool)
    (coord : List SymS) (biasOrLod : Option SymS)
    (ddx ddy : Option (List SymS)) (lane : Nat)
    (shadowRefOpt : Option SymS := none) : SymS :=
  let cLen := min 4 coord.length
  let (hasBias, bias) := match biasOrLod with
    | some b => (true, b)
    | none => (false, sUndef)
  let (hasShadowRef, sRef) := match shadowRefOpt with
    | some r => (true, r)
    | none => (false, sUndef)
  let (dLen, dx, dy) := match ddx, ddy with
    | some xs, some ys => (min 3 (max xs.length ys.length), xs, ys)
    | _, _ => (0, [], [])
  .sample { samplerIdx := sid, kind := kind, texType := tt, isDepth := isDepth,
            isShadow := isShadow, isHalf := isHalf, lane := lane }
    (coord.getD 0 sUndef) (coord.getD 1 sUndef) (coord.getD 2 sUndef) (coord.getD 3 sUndef) cLen
    bias hasBias sRef hasShadowRef
    (dx.getD 0 sUndef) (dx.getD 1 sUndef) (dx.getD 2 sUndef)
    (dy.getD 0 sUndef) (dy.getD 1 sUndef) (dy.getD 2 sUndef) dLen

def evalSymLeaf (O : ExtOracle) (env : RuntimeEnv) (irE : Nat → VecVal) : SymLeaf → SVal
  | .undef => .vUndef
  | .bool b => .vBool b
  | .i32 w => .vI32 w
  | .f32 b => .vF32 b
  | .f16 b => .vF16 b
  | .var id lane => (irE id).getD lane .vUndef
  | .input iid lane => (env.inputVal iid).getD lane .vUndef
  | .tileColor slot lane => (env.tileColor slot).getD lane .vUndef
  | .vertexId => .vI32 env.vertexId
  | .instanceId => .vI32 env.instanceId
  | .funcConst fcId => .vI32 (env.funcConst fcId)
  | .constInt idx lane => (env.constInt idx).getD lane .vUndef
  | .runtimeUniform src f4Idx lane => (env.runtimeUniform src f4Idx).getD lane .vUndef
  | .texWidth sid isD => .vI32 (O.texWidth sid isD)
  | .texHeight sid isD => .vI32 (O.texHeight sid isD)

def evalSymUnary (O : ExtOracle) : SymUnaryOp → SVal → SVal
  | .fneg, .vF32 x => .vF32 (O.fneg x)
  | .fabs, .vF32 x => .vF32 (O.fabs x)
  | .fneg16, .vF16 x => .vF16 (O.fneg16 x)
  | .fabs16, .vF16 x => .vF16 (O.fabs16 x)
  | .fsqrt, .vF32 x => .vF32 (O.fsqrt x)
  | .frsq, .vF32 x => .vF32 (O.frsq x)
  | .fexp2, .vF32 x => .vF32 (O.fexp2 x)
  | .flog2, .vF32 x => .vF32 (O.flog2 x)
  | .fexp, .vF32 x => .vF32 (O.fexp x)
  | .ffrc, .vF32 x => .vF32 (O.ffrc x)
  | .fsin, .vF32 x => .vF32 (O.fsin x)
  | .fcos, .vF32 x => .vF32 (O.fcos x)
  | .ffloor, .vF32 x => .vF32 (O.ffloor x)
  | .fround, .vF32 x => .vF32 (O.fround x)
  | .fsat, .vF32 x => .vF32 (O.fsat x)
  | .fsat16, .vF16 x => .vF16 (O.fsat16 x)
  | .fddx, .vF32 x => .vF32 (O.fddx x)
  | .fddy, .vF32 x => .vF32 (O.fddy x)
  | .rcpStrict, .vF32 x => .vF32 (O.rcpStrict x)
  | .rsqStrict, .vF32 x => .vF32 (O.rsqStrict x)
  | .log2Strict, .vF32 x => .vF32 (O.log2Strict x)
  | .sgn, .vF32 x => .vF32 (O.sgnD3d9 x)
  | .fpTrunc, .vF32 x => .vF16 (O.fpTrunc x)
  | .fpExt, .vF16 x => .vF32 (O.fpExt x)
  | .fpToSi, .vF32 x => .vI32 (O.fpToSi x)
  | .siToFp, .vI32 w => .vF32 (O.siToFp w)
  | .uiToFp, .vI32 w => .vF32 (O.uiToFp w)
  | .bitcastToI32, v => svalBitcastToI32 v
  | .bitcastToF32, v => svalBitcastToF32 v
  | .bNot, .vBool b => .vBool (!b)
  | _, _ => .vUndef

def evalSymBinary (O : ExtOracle) (mm : MathMode) : SymBinaryOp → SVal → SVal → SVal
  | .fbin op fm, .vF32 x, .vF32 y => .vF32 (O.fbin op fm x y)
  | .fbin16 op fm, .vF16 x, .vF16 y => .vF16 (O.fbin16 op fm x y)
  | .fdivArcp, .vF32 x, .vF32 y => .vF32 (O.fdivArcp x y)
  | .fmin, .vF32 x, .vF32 y => .vF32 (O.fmin x y)
  | .fmin16, .vF16 x, .vF16 y => .vF16 (O.fmin16 x y)
  | .fmax, .vF32 x, .vF32 y => .vF32 (O.fmax x y)
  | .fmax16, .vF16 x, .vF16 y => .vF16 (O.fmax16 x y)
  | .pow, x, .vF32 y =>
    if O.fcmp .oeq y bitsZeroF32 then .vF32 bitsOneF32
    else match x with
      | .vF32 xv => .vF32 (O.powD3d9 (mm == .fastMath) xv y)
      | _ => .vUndef
  | .slt, .vF32 x, .vF32 y => .vF32 (O.sltD3d9 x y)
  | .slt16, .vF16 x, .vF16 y => .vF16 (O.slt16D3d9 x y)
  | .sge, .vF32 x, .vF32 y => .vF32 (O.sgeD3d9 x y)
  | .sge16, .vF16 x, .vF16 y => .vF16 (O.sge16D3d9 x y)
  | .fcmp p, .vF32 x, .vF32 y => .vBool (O.fcmp p x y)
  | .fcmp16 p, .vF16 x, .vF16 y => .vBool (O.fcmp16 p x y)
  | .ibin op, .vI32 x, .vI32 y => .vI32 (evalIntBinOp op x y)
  | .icmp p, .vI32 x, .vI32 y => .vBool (evalIcmp p x y)
  | .bAnd, .vBool x, .vBool y => .vBool (x && y)
  | .bOr, .vBool x, .vBool y => .vBool (x || y)
  | .bXor, .vBool x, .vBool y => .vBool (xor x y)
  | _, _, _ => .vUndef

def evalSymTernary (O : ExtOracle) (mm : MathMode) : SymTernaryOp → SVal → SVal → SVal → SVal
  | .fma, .vF32 x, .vF32 y, .vF32 z => .vF32 (O.fma x y z)
  | .fma16, .vF16 x, .vF16 y, .vF16 z => .vF16 (O.fma16 x y z)
  | .lrp, .vF32 x, .vF32 y, .vF32 z => .vF32 (O.lrpD3d9 (mm == .fastMath) x y z)
  | .lrp16, .vF16 x, .vF16 y, .vF16 z => .vF16 (O.lrp16D3d9 (mm == .fastMath) x y z)
  | .cmp, .vF32 x, y, z => if O.fcmp .oge x bitsZeroF32 then y else z
  | .cmp16, .vF16 x, y, z => if O.fcmp16 .oge x bitsZeroF16 then y else z
  | .cnd, .vF32 x, y, z => if O.fcmp .ogt x bitsHalfF32 then y else z
  | .cnd16, .vF16 x, y, z => if O.fcmp16 .ogt x bitsHalfF16 then y else z
  | .select, .vBool true, t, _ => t
  | .select, .vBool false, _, f => f
  | _, _, _, _ => .vUndef

/-- Concrete denotation of `SymS`. `scVersions` maps `(sid, ver, idx)` to the
    exact `VecVal` stored at version `ver` (applied chronologically from `scratchLog`). -/
def evalSymS (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal) : SymS → SVal
  | .leaf l => evalSymLeaf O env irE l
  | .un op a => evalSymUnary O op (evalSymS O mm env irE scAt a)
  | .bin op a b =>
    evalSymBinary O mm op (evalSymS O mm env irE scAt a) (evalSymS O mm env irE scAt b)
  | .tri op a b c =>
    evalSymTernary O mm op (evalSymS O mm env irE scAt a)
      (evalSymS O mm env irE scAt b) (evalSymS O mm env irE scAt c)
  | .dot2 a0 a1 b0 b1 =>
    match evalSymS O mm env irE scAt a0, evalSymS O mm env irE scAt a1,
          evalSymS O mm env irE scAt b0, evalSymS O mm env irE scAt b1 with
    | .vF32 x0, .vF32 x1, .vF32 y0, .vF32 y1 => .vF32 (O.fdot2 x0 x1 y0 y1)
    | .vF16 x0, .vF16 x1, .vF16 y0, .vF16 y1 => .vF16 (O.fdot2_16 x0 x1 y0 y1)
    | _, _, _, _ => .vUndef
  | .dot3 a0 a1 a2 b0 b1 b2 =>
    match evalSymS O mm env irE scAt a0, evalSymS O mm env irE scAt a1,
          evalSymS O mm env irE scAt a2, evalSymS O mm env irE scAt b0,
          evalSymS O mm env irE scAt b1, evalSymS O mm env irE scAt b2 with
    | .vF32 x0, .vF32 x1, .vF32 x2, .vF32 y0, .vF32 y1, .vF32 y2 =>
      .vF32 (O.fdot3 x0 x1 x2 y0 y1 y2)
    | .vF16 x0, .vF16 x1, .vF16 x2, .vF16 y0, .vF16 y1, .vF16 y2 =>
      .vF16 (O.fdot3_16 x0 x1 x2 y0 y1 y2)
    | _, _, _, _, _, _ => .vUndef
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3 =>
    match evalSymS O mm env irE scAt a0, evalSymS O mm env irE scAt a1,
          evalSymS O mm env irE scAt a2, evalSymS O mm env irE scAt a3,
          evalSymS O mm env irE scAt b0, evalSymS O mm env irE scAt b1,
          evalSymS O mm env irE scAt b2, evalSymS O mm env irE scAt b3 with
    | .vF32 x0, .vF32 x1, .vF32 x2, .vF32 x3, .vF32 y0, .vF32 y1, .vF32 y2, .vF32 y3 =>
      .vF32 (O.fdot4 x0 x1 x2 x3 y0 y1 y2 y3)
    | .vF16 x0, .vF16 x1, .vF16 x2, .vF16 x3, .vF16 y0, .vF16 y1, .vF16 y2, .vF16 y3 =>
      .vF16 (O.fdot4_16 x0 x1 x2 x3 y0 y1 y2 y3)
    | _, _, _, _, _, _, _, _ => .vUndef
  | .constFloat idxExpr lane =>
    match evalSymS O mm env irE scAt idxExpr with
    | .vI32 i => (env.constFloat i.toNat).getD lane .vUndef
    | _ => .vUndef
  | .rawStreamLoad s byteOff tag =>
    match evalSymS O mm env irE scAt byteOff with
    | .vI32 off => env.vertexStreamLoad s off tag
    | _ => .vUndef
  | .scratchLoad sid ver idxExpr lane =>
    match evalSymS O mm env irE scAt idxExpr with
    | .vI32 i => (scAt sid ver i.toNat).getD lane .vUndef
    | _ => .vUndef
  | .sample m c0 c1 c2 c3 cLen bias hasBias sRef hasShadowRef d0 d1 d2 d3 d4 d5 dLen =>
    let e0 := evalSymS O mm env irE scAt c0
    let e1 := evalSymS O mm env irE scAt c1
    let e2 := evalSymS O mm env irE scAt c2
    let e3 := evalSymS O mm env irE scAt c3
    let cv := [e0, e1, e2, e3].take cLen
    let bv := if hasBias then some (evalSymS O mm env irE scAt bias) else none
    let rv := if hasShadowRef then some (evalSymS O mm env irE scAt sRef) else none
    let dx0 := evalSymS O mm env irE scAt d0
    let dx1 := evalSymS O mm env irE scAt d1
    let dx2 := evalSymS O mm env irE scAt d2
    let dy0 := evalSymS O mm env irE scAt d3
    let dy1 := evalSymS O mm env irE scAt d4
    let dy2 := evalSymS O mm env irE scAt d5
    let dvx := if dLen > 0 then some ([dx0, dx1, dx2].take dLen) else none
    let dvy := if dLen > 0 then some ([dy0, dy1, dy2].take dLen) else none
    (O.sampleTex { samplerIdx := m.samplerIdx, kind := m.kind, texType := m.texType
                   isDepth := m.isDepth, isShadow := m.isShadow, isHalf := m.isHalf
                   coord := cv, biasOrLod := bv, ddx := dvx, ddy := dvy
                   shadowRef := rv }).getD m.lane .vUndef

def evalSymV (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal) (v : SymV) : VecVal :=
  v.map (evalSymS O mm env irE scAt)

-- ============================================================================
-- Smart Constructors & 1-to-1 Soundness Lemmas (`LawfulOracle`)
-- ============================================================================

def mkFsub (fm : Bool) (a b : SymS) : SymS :=
  if a = sF32 bitsNegZeroF32 then .un .fneg b
  else .bin (.fbin .sub fm) a b

theorem evalSymS_mkFsub (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (fm : Bool) (a b : SymS) :
    evalSymS O mm env irE scAt (mkFsub fm a b) =
      evalSymS O mm env irE scAt (.bin (.fbin .sub fm) a b) := by
  unfold mkFsub
  by_cases ha : a = sF32 bitsNegZeroF32
  · subst ha
    simp only [↓reduceIte, evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary]
    cases evalSymS O mm env irE scAt b with
    | vF32 x => simp [hL.fsub_negZero fm x]
    | _ => rfl
  · simp [ha]

def mkFsub16 (fm : Bool) (a b : SymS) : SymS :=
  if a = sF16 bitsNegZeroF16 then .un .fneg16 b
  else .bin (.fbin16 .sub fm) a b

theorem evalSymS_mkFsub16 (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (fm : Bool) (a b : SymS) :
    evalSymS O mm env irE scAt (mkFsub16 fm a b) =
      evalSymS O mm env irE scAt (.bin (.fbin16 .sub fm) a b) := by
  unfold mkFsub16
  by_cases ha : a = sF16 bitsNegZeroF16
  · subst ha
    simp only [↓reduceIte, evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary]
    cases evalSymS O mm env irE scAt b with
    | vF16 x => simp [hL.fsub16_negZero fm x]
    | _ => rfl
  · simp [ha]

def mkBoolXor (a b : SymS) : SymS :=
  if b = sBool true then .un .bNot a
  else .bin .bXor a b

theorem evalSymS_mkBoolXor (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a b : SymS) :
    evalSymS O mm env irE scAt (mkBoolXor a b) =
      evalSymS O mm env irE scAt (.bin .bXor a b) := by
  unfold mkBoolXor
  by_cases hb : b = sBool true
  · subst hb
    simp only [↓reduceIte, evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary]
    cases evalSymS O mm env irE scAt a with
    | vBool x => simp
    | _ => rfl
  · simp [hb]

def mkFma (mm : MathMode) (a b c : SymS) : SymS :=
  match a with
  | .bin (.fbin .sub fm) bx cx =>
    if fm == (mm == .fastMath) && cx = c then .tri .lrp b bx c else .tri .fma a b c
  | .un .fneg cx =>
    if cx = c then .tri .lrp b (sF32 bitsNegZeroF32) c else .tri .fma a b c
  | _ => .tri .fma a b c

theorem evalSymS_mkFma (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a b c : SymS) :
    evalSymS O mm env irE scAt (mkFma mm a b c) =
      evalSymS O mm env irE scAt (.tri .fma a b c) := by
  unfold mkFma
  cases a with
  | bin op bx cx =>
    cases op with
    | fbin fop fm =>
      cases fop <;> try rfl
      dsimp only
      by_cases hcond : (fm == (mm == .fastMath) && decide (cx = c)) = true
      · simp only [hcond, ↓reduceIte]
        simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hcond
        rcases hcond with ⟨rfl, rfl⟩
        simp only [evalSymS, evalSymTernary, evalSymBinary, ExtOracle.lrpD3d9]
        cases evalSymS O mm env irE scAt bx <;>
        cases evalSymS O mm env irE scAt cx <;>
        cases evalSymS O mm env irE scAt b <;> rfl
      · simp only [hcond, Bool.false_eq_true, ↓reduceIte]
    | _ => rfl
  | un op cx =>
    cases op <;> try rfl
    dsimp only
    by_cases hcx : cx = c
    · subst hcx
      simp only [↓reduceIte, evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary,
                 ExtOracle.lrpD3d9]
      cases evalSymS O mm env irE scAt cx <;>
        cases evalSymS O mm env irE scAt b <;>
        simp [hL.fsub_negZero (mm == .fastMath)]
    · simp [hcx]
  | _ => rfl

def mkFma16 (mm : MathMode) (a b c : SymS) : SymS :=
  match a with
  | .bin (.fbin16 .sub fm) bx cx =>
    if fm == (mm == .fastMath) && cx = c then .tri .lrp16 b bx c else .tri .fma16 a b c
  | .un .fneg16 cx =>
    if cx = c then .tri .lrp16 b (sF16 bitsNegZeroF16) c else .tri .fma16 a b c
  | _ => .tri .fma16 a b c

theorem evalSymS_mkFma16 (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a b c : SymS) :
    evalSymS O mm env irE scAt (mkFma16 mm a b c) =
      evalSymS O mm env irE scAt (.tri .fma16 a b c) := by
  unfold mkFma16
  cases a with
  | bin op bx cx =>
    cases op with
    | fbin16 fop fm =>
      cases fop <;> try rfl
      dsimp only
      by_cases hcond : (fm == (mm == .fastMath) && decide (cx = c)) = true
      · simp only [hcond, ↓reduceIte]
        simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hcond
        rcases hcond with ⟨rfl, rfl⟩
        simp only [evalSymS, evalSymTernary, evalSymBinary, ExtOracle.lrp16D3d9]
        cases evalSymS O mm env irE scAt bx <;>
        cases evalSymS O mm env irE scAt cx <;>
        cases evalSymS O mm env irE scAt b <;> rfl
      · simp only [hcond, Bool.false_eq_true, ↓reduceIte]
    | _ => rfl
  | un op cx =>
    cases op <;> try rfl
    dsimp only
    by_cases hcx : cx = c
    · subst hcx
      simp only [↓reduceIte, evalSymS, evalSymLeaf, evalSymUnary, evalSymTernary,
                 ExtOracle.lrp16D3d9]
      cases evalSymS O mm env irE scAt cx <;>
        cases evalSymS O mm env irE scAt b <;>
        simp [hL.fsub16_negZero (mm == .fastMath)]
    · simp [hcx]
  | _ => rfl

def canonPowNonZero (mm : MathMode) (a : SymS) (k : F32Bits) : SymS :=
  if k != bitsZeroF32 && k != bitsNegZeroF32 && !isNaNBits k then
    .bin .pow a (sF32 k)
  else
    .un .fexp2 (.bin (.fbin .mul (mm == .fastMath)) (sF32 k) (.un .flog2 a))

theorem evalSymS_canonPowNonZero (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a : SymS) (k : F32Bits) :
    evalSymS O mm env irE scAt (canonPowNonZero mm a k) =
      evalSymS O mm env irE scAt
        (.un .fexp2 (.bin (.fbin .mul (mm == .fastMath)) (sF32 k) (.un .flog2 a))) := by
  unfold canonPowNonZero
  split
  · rename_i h
    simp only [Bool.and_eq_true, bne_iff_ne, Bool.not_eq_true'] at h
    rcases h with ⟨⟨h1, h2⟩, h3⟩
    have hneq := hL.pow_nonzero_const k h1 h2 h3
    simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary, ExtOracle.powD3d9, hneq]
    cases evalSymS O mm env irE scAt a <;> simp
  · rfl

def mkExp2 (mm : MathMode) (a : SymS) : SymS :=
  match a with
  | .bin (.fbin .mul fm) x (.leaf (.f32 k)) =>
    if fm == (mm == .fastMath) && k = bitsLog2EF32 then .un .fexp x else .un .fexp2 a
  | .bin (.fbin .mul fm) (.leaf (.f32 k)) (.un .flog2 baseA) =>
    if fm == (mm == .fastMath) then canonPowNonZero mm baseA k else .un .fexp2 a
  | _ => .un .fexp2 a

theorem evalSymS_mkExp2 (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a : SymS) :
    evalSymS O mm env irE scAt (mkExp2 mm a) =
      evalSymS O mm env irE scAt (.un .fexp2 a) := by
  unfold mkExp2
  cases a with
  | bin op lhs rhs =>
    cases op with
    | fbin fop fm =>
      cases fop <;> try rfl
      cases rhs with
      | leaf rl =>
        cases rl with
        | f32 k =>
          dsimp only
          by_cases hk : (fm == (mm == .fastMath) && decide (k = bitsLog2EF32)) = true
          · simp only [hk, ↓reduceIte]
            simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hk
            rcases hk with ⟨rfl, rfl⟩
            simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary]
            cases evalSymS O mm env irE scAt lhs with
            | vF32 v => simp [hL.exp_as_exp2 (mm == .fastMath) v]
            | _ => rfl
          · simp only [hk, Bool.false_eq_true, ↓reduceIte]
        | _ => rfl
      | un uOp baseA =>
        cases uOp <;> try rfl
        cases lhs with
        | leaf ll =>
          cases ll with
          | f32 k =>
            dsimp only
            by_cases hfm : (fm == (mm == .fastMath)) = true
            · simp only [hfm, ↓reduceIte]
              have hfm' : fm = (mm == .fastMath) := beq_iff_eq.mp hfm
              subst hfm'
              exact evalSymS_canonPowNonZero O hL mm env irE scAt baseA k
            · simp only [hfm, Bool.false_eq_true, ↓reduceIte]
          | _ => rfl
        | _ => rfl
      | _ => rfl
    | _ => rfl
  | _ => rfl

def mkSqrt (a : SymS) : SymS :=
  match a with
  | .un .fabs x => .bin .pow x (sF32 bitsHalfF32)
  | _ => .un .fsqrt a

def mkRsq (a : SymS) : SymS :=
  match a with
  | .un .fabs x => .bin .pow x (sF32 bitsNegHalfF32)
  | _ => .un .frsq a

def mkFmul (_mm : MathMode) (fm : Bool) (a b : SymS) : SymS :=
  if fm == false then
    match a, b with
    | .bin (.fbin .mul fm1) (.bin .pow x1 (.leaf (.f32 e1))) (.bin .pow x2 (.leaf (.f32 e2))),
      .bin .pow x3 (.leaf (.f32 e3)) =>
      if fm1 == false && x1 = x2 && x2 = x3 &&
         e1 = bitsNegHalfF32 && e2 = bitsNegHalfF32 && e3 = bitsNegHalfF32 then
        .bin .pow x1 (sF32 bitsNegThreeHalvesF32)
      else .bin (.fbin .mul fm) a b
    | _, _ => .bin (.fbin .mul fm) a b
  else .bin (.fbin .mul fm) a b

theorem evalSymS_mkRsq (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a : SymS) :
    evalSymS O mm env irE scAt (mkRsq a) =
      evalSymS O mm env irE scAt (.un .frsq a) := by
  unfold mkRsq
  cases a with
  | un uop x =>
    cases uop <;> try rfl
    simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary]
    cases evalSymS O mm env irE scAt x with
    | vF32 v =>
      have hp := hL.pow_neg_half (mm == .fastMath) v
      cases h0 : O.fcmp .oeq bitsNegHalfF32 bitsZeroF32 <;>
        simp [ExtOracle.powD3d9, h0] at hp ⊢ <;> exact hp
    | _ =>
      have hNH := hL.pow_nonzero_const bitsNegHalfF32 (by decide) (by decide) (by decide)
      simp [hNH]
  | _ => rfl

theorem evalSymS_mkFmul (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (fm : Bool) (a b : SymS) :
    evalSymS O mm env irE scAt (mkFmul mm fm a b) =
      evalSymS O mm env irE scAt (.bin (.fbin .mul fm) a b) := by
  unfold mkFmul
  by_cases hfm : (fm == false) = true
  · simp only [hfm, ↓reduceIte]
    have hfmEq : fm = false := beq_iff_eq.mp hfm
    subst hfmEq
    cases a with
    | bin op1 l1 r1 =>
      cases op1 with
      | fbin fop1 fm1 =>
        cases fop1 <;> try rfl
        cases l1 with
        | bin opL x1 e1 =>
          cases opL <;> try rfl
          cases e1 with
          | leaf le1 =>
            cases le1 with
            | f32 ev1 =>
              cases r1 with
              | bin opR x2 e2 =>
                cases opR <;> try rfl
                cases e2 with
                | leaf le2 =>
                  cases le2 with
                  | f32 ev2 =>
                    cases b with
                    | bin opB x3 e3 =>
                      cases opB <;> try rfl
                      cases e3 with
                      | leaf le3 =>
                        cases le3 with
                        | f32 ev3 =>
                          dsimp only
                          by_cases hc :
                              (fm1 == false && decide (x1 = x2) && decide (x2 = x3) &&
                               decide (ev1 = bitsNegHalfF32) && decide (ev2 = bitsNegHalfF32) &&
                               decide (ev3 = bitsNegHalfF32)) = true
                          · simp only [hc, ↓reduceIte]
                            simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hc
                            rcases hc with ⟨⟨⟨⟨⟨rfl, rfl⟩, rfl⟩, rfl⟩, rfl⟩, rfl⟩
                            have hNH := hL.pow_nonzero_const bitsNegHalfF32 (by decide) (by decide) (by decide)
                            have hNTH := hL.pow_nonzero_const bitsNegThreeHalvesF32 (by decide) (by decide) (by decide)
                            simp only [evalSymS, evalSymLeaf, evalSymBinary, hNH, hNTH,
                              Bool.false_eq_true, ↓reduceIte]
                            cases evalSymS O mm env irE scAt x1 with
                            | vF32 v =>
                              simp only [hL.pow_neg_half (mm == .fastMath) v,
                                hL.pow_neg_three_halves_nofm (mm == .fastMath) v]
                            | _ => rfl
                          · simp only [hc, Bool.false_eq_true, ↓reduceIte]
                        | _ => rfl
                      | _ => rfl
                    | _ => rfl
                  | _ => rfl
                | _ => rfl
              | _ => rfl
            | _ => rfl
          | _ => rfl
        | _ => rfl
      | _ => rfl
    | _ => rfl
  · simp only [hfm, Bool.false_eq_true, ↓reduceIte]

def mkFround : SymS → SymS
  | .un .fround x => .un .fround x
  | .un .ffloor x => .un .ffloor x
  | x => .un .fround x

theorem evalSymS_mkFround (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a : SymS) :
    evalSymS O mm env irE scAt (mkFround a) =
      evalSymS O mm env irE scAt (.un .fround a) := by
  unfold mkFround
  cases a with
  | un uop x =>
    cases uop <;> try rfl
    · simp only [evalSymS, evalSymUnary]
      cases evalSymS O mm env irE scAt x with
      | vF32 v => exact congrArg SVal.vF32 (hL.round_floor v).symm
      | _ => rfl
    · simp only [evalSymS, evalSymUnary]
      cases evalSymS O mm env irE scAt x with
      | vF32 v => exact congrArg SVal.vF32 (hL.round_round v).symm
      | _ => rfl
  | _ => rfl

/-- Recognizes FXC's `vs_3_0` `trunc(x)` lowering:
    `fma(slt(x, -x), slt(-frc(x), frc(x)), x + -frc(x))` (allowing commuted
    operands on `fma` and `add`). -/
def isFxcLt0 (x : SymS) : SymS → Bool
  | .bin .slt x1 (.un .fneg x2) => decide (x1 = x ∧ x2 = x)
  | _ => false

def isFxcFrcNz (x : SymS) : SymS → Bool
  | .bin .slt (.un .fneg (.un .ffrc x1)) (.un .ffrc x2) => decide (x1 = x ∧ x2 = x)
  | _ => false

theorem isFxcLt0_eq {x s : SymS} (h : isFxcLt0 x s = true) :
    s = .bin .slt x (.un .fneg x) := by
  unfold isFxcLt0 at h
  split at h
  · simp only [decide_eq_true_eq] at h
    rw [h.1, h.2]
  · cases h

theorem isFxcFrcNz_eq {x s : SymS} (h : isFxcFrcNz x s = true) :
    s = .bin .slt (.un .fneg (.un .ffrc x)) (.un .ffrc x) := by
  unfold isFxcFrcNz at h
  split at h
  · simp only [decide_eq_true_eq] at h
    rw [h.1, h.2]
  · cases h

def extractFxcFloor? : SymS → Option (SymS × Bool × Bool)
  | .bin (.fbin .add fm) x (.un .fneg (.un .ffrc y)) => if x = y then some (x, fm, false) else none
  | .bin (.fbin .add fm) (.un .fneg (.un .ffrc y)) x => if x = y then some (x, fm, true) else none
  | _ => none

theorem extractFxcFloor?_sound {c x : SymS} {fm sw : Bool}
    (h : extractFxcFloor? c = some (x, fm, sw)) :
    c = (if sw then .bin (.fbin .add fm) (.un .fneg (.un .ffrc x)) x
         else .bin (.fbin .add fm) x (.un .fneg (.un .ffrc x))) := by
  unfold extractFxcFloor? at h
  split at h
  · split at h
    · rename_i heq
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      rcases h with ⟨rfl, rfl, rfl⟩
      simp_all
    · cases h
  · split at h
    · rename_i heq
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      rcases h with ⟨rfl, rfl, rfl⟩
      simp_all
    · cases h
  · cases h

def matchFxcTrunc? : SymS → Option SymS
  | .tri .fma a b c =>
    match extractFxcFloor? c with
    | some (x, _, _) =>
      if (isFxcLt0 x a && isFxcFrcNz x b) || (isFxcLt0 x b && isFxcFrcNz x a) then some x else none
    | none => none
  | _ => none

theorem matchFxcTrunc?_sound {inner x : SymS} (h : matchFxcTrunc? inner = some x) :
    ∃ (fm swapFma swapAdd : Bool),
      let frc := SymS.un .ffrc x
      let negFrc := SymS.un .fneg frc
      let flr := if swapAdd then SymS.bin (.fbin .add fm) negFrc x
                 else SymS.bin (.fbin .add fm) x negFrc
      let nz := SymS.bin .slt negFrc frc
      let lt0 := SymS.bin .slt x (.un .fneg x)
      inner = if swapFma then SymS.tri .fma nz lt0 flr else SymS.tri .fma lt0 nz flr := by
  unfold matchFxcTrunc? at h
  split at h
  · rename_i a b c
    cases hf : extractFxcFloor? c with
    | none => simp [hf] at h
    | some p =>
      rcases p with ⟨x0, fm, swAdd⟩
      simp only [hf] at h
      split at h
      · rename_i hcond
        simp only [Option.some.injEq] at h
        subst h
        have hC := extractFxcFloor?_sound hf
        simp only [Bool.or_eq_true, Bool.and_eq_true] at hcond
        rcases hcond with ⟨h1, h2⟩ | ⟨h1, h2⟩
        · exact ⟨fm, false, swAdd, by rw [isFxcLt0_eq h1, isFxcFrcNz_eq h2, hC]; rfl⟩
        · exact ⟨fm, true, swAdd, by rw [isFxcLt0_eq h1, isFxcFrcNz_eq h2, hC]; rfl⟩
      · cases h
  · cases h

def mkFpToSi : SymS → SymS
  | .un .fround inner =>
    match matchFxcTrunc? inner with
    | some x => .un .fpToSi x
    | none => .un .fpToSi (.un .fround inner)
  | s => .un .fpToSi s

theorem evalSymS_mkFpToSi (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a : SymS) :
    evalSymS O mm env irE scAt (mkFpToSi a) =
      evalSymS O mm env irE scAt (.un .fpToSi a) := by
  unfold mkFpToSi
  cases a with
  | un uop inner =>
    cases uop <;> try rfl
    dsimp only
    cases hm : matchFxcTrunc? inner with
    | none => rfl
    | some x =>
      rcases matchFxcTrunc?_sound hm with ⟨fm, swapFma, swapAdd, hInner⟩
      subst hInner
      have hStep : ∀ (sf sa : Bool),
          evalSymS O mm env irE scAt (.un .fpToSi x) =
          evalSymS O mm env irE scAt (.un .fpToSi (.un .fround (
            if sf then
              .tri .fma (.bin .slt (.un .fneg (.un .ffrc x)) (.un .ffrc x))
                (.bin .slt x (.un .fneg x))
                (if sa then .bin (.fbin .add fm) (.un .fneg (.un .ffrc x)) x
                 else .bin (.fbin .add fm) x (.un .fneg (.un .ffrc x)))
            else
              .tri .fma (.bin .slt x (.un .fneg x))
                (.bin .slt (.un .fneg (.un .ffrc x)) (.un .ffrc x))
                (if sa then .bin (.fbin .add fm) (.un .fneg (.un .ffrc x)) x
                 else .bin (.fbin .add fm) x (.un .fneg (.un .ffrc x)))))) := by
        intro sf sa
        cases sf <;> cases sa <;>
          cases hx : evalSymS O mm env irE scAt x <;>
          simp [evalSymS, evalSymUnary, evalSymBinary, evalSymTernary, hx]
        · exact (hL.fpToSi_fround_fxcTrunc fm false false _).symm
        · exact (hL.fpToSi_fround_fxcTrunc fm false true _).symm
        · exact (hL.fpToSi_fround_fxcTrunc fm true false _).symm
        · exact (hL.fpToSi_fround_fxcTrunc fm true true _).symm
      exact hStep swapFma swapAdd
  | _ => rfl

theorem evalSymS_mkSqrt (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a : SymS) :
    evalSymS O mm env irE scAt (mkSqrt a) =
      evalSymS O mm env irE scAt (.un .fsqrt a) := by
  unfold mkSqrt
  cases a with
  | un uop x =>
    cases uop <;> try rfl
    simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary]
    cases evalSymS O mm env irE scAt x with
    | vF32 v =>
      have hp := hL.pow_half (mm == .fastMath) v
      cases h0 : O.fcmp .oeq bitsHalfF32 bitsZeroF32 <;>
        simp [ExtOracle.powD3d9, h0] at hp ⊢ <;> exact hp
    | _ =>
      have hHalf := hL.pow_nonzero_const bitsHalfF32 (by decide) (by decide) (by decide)
      simp [hHalf]
  | _ => rfl

def mkSelect (mm : MathMode) (cond t f : SymS) : SymS :=
  match cond, t, f with
  | .bin (.fcmp .olt) a b, .leaf (.f32 o), .leaf (.f32 z) =>
    if o = bitsOneF32 ∧ z = bitsZeroF32 then .bin .slt a b
    else .tri .select cond t f
  | .bin (.fcmp16 .olt) a b, .leaf (.f16 o), .leaf (.f16 z) =>
    if o = bitsOneF16 ∧ z = bitsZeroF16 then .bin .slt16 a b
    else .tri .select cond t f
  | .bin (.fcmp .oge) a b, .leaf (.f32 o), .leaf (.f32 z) =>
    if o = bitsOneF32 ∧ z = bitsZeroF32 then .bin .sge a b
    else if b = sF32 bitsZeroF32 then .tri .cmp a t f
    else .tri .select cond t f
  | .bin (.fcmp16 .oge) a b, .leaf (.f16 o), .leaf (.f16 z) =>
    if o = bitsOneF16 ∧ z = bitsZeroF16 then .bin .sge16 a b
    else if b = sF16 bitsZeroF16 then .tri .cmp16 a t f
    else .tri .select cond t f
  | .bin (.fcmp .oge) a (.leaf (.f32 z)), _, _ =>
    if z = bitsZeroF32 then .tri .cmp a t f
    else .tri .select cond t f
  | .bin (.fcmp16 .oge) a (.leaf (.f16 z)), _, _ =>
    if z = bitsZeroF16 then .tri .cmp16 a t f
    else .tri .select cond t f
  | .bin (.fcmp16 .ogt) a (.leaf (.f16 h)), _, _ =>
    if h = bitsHalfF16 then .tri .cnd16 a t f
    else .tri .select cond t f
  | .bin (.fcmp .ogt) a (.leaf (.f32 h)), _, _ =>
    if h = bitsHalfF32 then .tri .cnd a t f
    else match t, f with
      | .leaf (.f32 o),
        .tri .select (.bin (.fcmp .olt) x2 (.leaf (.f32 z2))) n1 (.leaf (.f32 z3)) =>
        if h = bitsZeroF32 ∧ o = bitsOneF32 ∧ x2 = a ∧ z2 = bitsZeroF32 ∧
           z3 = bitsZeroF32 ∧ n1 = .un .fneg (sF32 bitsOneF32) then
          .un .sgn a
        else .tri .select cond t f
      | .tri .select (.bin (.fcmp .olt) hi (.leaf (.f32 loB))) (.leaf (.f32 loB2)) hi2,
        .leaf (.f32 fb) =>
        if h = bitsZeroF32 ∧ hi = hi2 ∧ loB = loB2 then
          match hi with
          | .tri .select (.bin (.fcmp .ogt) raw (.leaf (.f32 fm))) (.leaf (.f32 fm2)) raw2 =>
            if fm = bitsFltMaxF32 ∧ fm2 = bitsFltMaxF32 ∧ raw = raw2 then
              match raw with
              | .un .frsq (.tri .select (.bin (.fcmp .ogt) a2 (.leaf (.f32 z2))) a3 (.leaf (.f32 o2))) =>
                if a2 = a ∧ a3 = a ∧ z2 = bitsZeroF32 ∧ o2 = bitsOneF32 ∧
                   loB = bitsZeroF32 ∧ fb = bitsFltMaxF32 then
                  .un .rsqStrict a
                else .tri .select cond t f
              | .un .flog2 (.tri .select (.bin (.fcmp .ogt) a2 (.leaf (.f32 z2))) a3 (.leaf (.f32 o2))) =>
                if a2 = a ∧ a3 = a ∧ z2 = bitsZeroF32 ∧ o2 = bitsOneF32 ∧
                   loB = bitsNegFltMaxF32 ∧ fb = bitsNegFltMaxF32 then
                  .un .log2Strict a
                else .tri .select cond t f
              | _ => .tri .select cond t f
            else .tri .select cond t f
          | _ => .tri .select cond t f
        else .tri .select cond t f
      | _, _ => .tri .select cond t f
  | .bin (.fcmp .oeq) x (.leaf (.f32 z)), .leaf (.f32 tBits), other =>
    if z = bitsZeroF32 ∧ tBits = bitsFltMaxF32 then
      match other with
      | .tri .select (.bin (.fcmp .olt) hi (.leaf (.f32 nfm))) (.leaf (.f32 nfm2)) hi2 =>
        if nfm = bitsNegFltMaxF32 ∧ nfm2 = bitsNegFltMaxF32 ∧ hi = hi2 then
          match hi with
          | .tri .select (.bin (.fcmp .ogt) raw (.leaf (.f32 fm))) (.leaf (.f32 fm2)) raw2 =>
            if fm = bitsFltMaxF32 ∧ fm2 = bitsFltMaxF32 ∧ raw = raw2 then
              match raw with
              | .bin (.fbin .div false) (.leaf (.f32 oneB)) denom =>
                if oneB = bitsOneF32 ∧ denom = x then .un .rcpStrict x
                else .tri .select cond t f
              | _ => .tri .select cond t f
            else .tri .select cond t f
          | _ => .tri .select cond t f
        else .tri .select cond t f
      | _ => .tri .select cond t f
    else if z = bitsZeroF32 ∧ tBits = bitsOneF32 then
      match other with
      | .un .fexp2 (.bin (.fbin .mul fm) expR (.un .flog2 baseA)) =>
        if fm == (mm == .fastMath) && expR = x then .bin .pow baseA x else .tri .select cond t f
      | .bin .pow baseA expR =>
        if expR = x then .bin .pow baseA x else .tri .select cond t f
      | _ => .tri .select cond t f
    else .tri .select cond t f
  | _, _, _ => .tri .select cond t f

theorem evalSymS_mkSelect (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (cond t f : SymS) :
    evalSymS O mm env irE scAt (mkSelect mm cond t f) =
      evalSymS O mm env irE scAt (.tri .select cond t f) := by
  unfold mkSelect
  split
  · split
    · rename_i h
      rcases h with ⟨rfl, rfl⟩
      simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary, ExtOracle.sltD3d9]
      cases ha : evalSymS O mm env irE scAt _ <;> cases hb : evalSymS O mm env irE scAt _ <;>
        try rfl
      rename_i x y
      cases hc : O.fcmp .olt x y <;> simp [hc]
    · rfl
  · split
    · rename_i h
      rcases h with ⟨rfl, rfl⟩
      simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary, ExtOracle.slt16D3d9]
      cases ha : evalSymS O mm env irE scAt _ <;> cases hb : evalSymS O mm env irE scAt _ <;>
        try rfl
      rename_i x y
      cases hc : O.fcmp16 .olt x y <;> simp [hc]
    · rfl
  · split
    · rename_i h
      rcases h with ⟨rfl, rfl⟩
      simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary, ExtOracle.sgeD3d9]
      cases ha : evalSymS O mm env irE scAt _ <;> cases hb : evalSymS O mm env irE scAt _ <;>
        try rfl
      rename_i x y
      cases hc : O.fcmp .oge x y <;> simp [hc]
    · split
      · rename_i _ hb
        subst hb
        simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary]
        cases ha : evalSymS O mm env irE scAt _ <;> try rfl
        rename_i x
        cases hc : O.fcmp .oge x bitsZeroF32 <;> simp [hc]
      · rfl
  · split
    · rename_i h
      rcases h with ⟨rfl, rfl⟩
      simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary, ExtOracle.sge16D3d9]
      cases ha : evalSymS O mm env irE scAt _ <;> cases hb : evalSymS O mm env irE scAt _ <;>
        try rfl
      rename_i x y
      cases hc : O.fcmp16 .oge x y <;> simp [hc]
    · split
      · rename_i _ hb
        subst hb
        simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary]
        cases ha : evalSymS O mm env irE scAt _ <;> try rfl
        rename_i x
        cases hc : O.fcmp16 .oge x bitsZeroF16 <;> simp [hc]
      · rfl
  · split
    · rename_i h
      subst h
      simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary]
      cases ha : evalSymS O mm env irE scAt _ <;> try rfl
      rename_i x
      cases hc : O.fcmp .oge x bitsZeroF32 <;> simp [hc]
    · rfl
  · split
    · rename_i h
      subst h
      simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary]
      cases ha : evalSymS O mm env irE scAt _ <;> try rfl
      rename_i x
      cases hc : O.fcmp16 .oge x bitsZeroF16 <;> simp [hc]
    · rfl
  · split
    · rename_i h
      subst h
      simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary]
      cases ha : evalSymS O mm env irE scAt _ <;> try rfl
      rename_i x
      cases hc : O.fcmp16 .ogt x bitsHalfF16 <;> simp [hc]
    · rfl
  · split
    · rename_i h
      subst h
      simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary]
      cases ha : evalSymS O mm env irE scAt _ <;> try rfl
      rename_i x
      cases hc : O.fcmp .ogt x bitsHalfF32 <;> simp [hc]
    · split
      · split
        · rename_i hc
          rcases hc with ⟨rfl, rfl, rfl, rfl, rfl, rfl⟩
          simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary,
                     evalSymTernary, ExtOracle.sgnD3d9]
          cases ha : evalSymS O mm env irE scAt _ <;> try rfl
          rename_i x
          cases h1 : O.fcmp .ogt x bitsZeroF32 <;> cases h2 : O.fcmp .olt x bitsZeroF32 <;>
            simp [h1, h2]
        · rfl
      · split
        · rename_i hOuter
          rcases hOuter with ⟨rfl, rfl, rfl⟩
          split
          · split
            · rename_i hHi
              rcases hHi with ⟨rfl, rfl, rfl⟩
              split
              · split
                · rename_i hRsq
                  rcases hRsq with ⟨rfl, rfl, rfl, rfl, rfl, rfl⟩
                  simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary,
                             evalSymTernary, ExtOracle.rsqStrict]
                  cases ha : evalSymS O mm env irE scAt _ <;> try rfl
                  rename_i x
                  cases hPos : O.fcmp .ogt x bitsZeroF32
                  · simp [hPos]
                  · simp only [hPos, ↓reduceIte]
                    cases h1' : O.fcmp .ogt (O.frsq x) bitsFltMaxF32
                    · simp only [Bool.false_eq_true, ↓reduceIte]
                      cases h2' : O.fcmp .olt (O.frsq x) bitsZeroF32 <;> simp
                    · simp only [↓reduceIte]
                      cases h2' : O.fcmp .olt bitsFltMaxF32 bitsZeroF32 <;> simp
                · rfl
              · split
                · rename_i hLog
                  rcases hLog with ⟨rfl, rfl, rfl, rfl, rfl, rfl⟩
                  simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary,
                             evalSymTernary, ExtOracle.log2Strict]
                  cases ha : evalSymS O mm env irE scAt _ <;> try rfl
                  rename_i x
                  cases hPos : O.fcmp .ogt x bitsZeroF32
                  · simp [hPos]
                  · simp only [hPos, ↓reduceIte]
                    cases h1' : O.fcmp .ogt (O.flog2 x) bitsFltMaxF32
                    · simp only [Bool.false_eq_true, ↓reduceIte]
                      cases h2' : O.fcmp .olt (O.flog2 x) bitsNegFltMaxF32 <;> simp
                    · simp only [↓reduceIte]
                      cases h2' : O.fcmp .olt bitsFltMaxF32 bitsNegFltMaxF32 <;> simp
                · rfl
              · rfl
            · rfl
          · rfl
        · rfl
      · rfl
  · split
    · rename_i hrcp
      rcases hrcp with ⟨rfl, rfl⟩
      split
      · split
        · rename_i h1
          rcases h1 with ⟨rfl, rfl, rfl⟩
          split
          · split
            · rename_i h2
              rcases h2 with ⟨rfl, rfl, rfl⟩
              split
              · split
                · rename_i h3
                  rcases h3 with ⟨rfl, rfl⟩
                  simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary,
                             evalSymTernary, ExtOracle.rcpStrict]
                  cases ha : evalSymS O mm env irE scAt _ <;> try rfl
                  rename_i x
                  cases h1' : O.fcmp .oeq x bitsZeroF32
                  · simp only [h1', Bool.false_eq_true, ↓reduceIte]
                    cases h2' : O.fcmp .ogt (O.fbin .div false bitsOneF32 x) bitsFltMaxF32
                    · simp only [Bool.false_eq_true, ↓reduceIte]
                      cases h3' : O.fcmp .olt (O.fbin .div false bitsOneF32 x) bitsNegFltMaxF32 <;>
                        simp
                    · simp only [↓reduceIte]
                      cases h3' : O.fcmp .olt bitsFltMaxF32 bitsNegFltMaxF32 <;> simp
                  · simp [h1']
                · rfl
              · rfl
            · rfl
          · rfl
        · rfl
      · rfl
    · split
      · rename_i _ hpow
        rcases hpow with ⟨rfl, rfl⟩
        split
        · split
          · rename_i hEq
            simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hEq
            rcases hEq with ⟨rfl, rfl⟩
            simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary,
                       evalSymTernary, ExtOracle.powD3d9]
            cases ha : evalSymS O mm env irE scAt _ <;> cases hb : evalSymS O mm env irE scAt _ <;>
              try rfl
            · rename_i x y
              cases h1' : O.fcmp .oeq y bitsZeroF32 <;> simp [h1']
            · rename_i x y
              cases h1' : O.fcmp .oeq y bitsZeroF32 <;> simp [h1']
            · rename_i x y
              cases h1' : O.fcmp .oeq y bitsZeroF32 <;> simp [h1']
            · rename_i x y
              cases h1' : O.fcmp .oeq y bitsZeroF32 <;> simp [h1']
            · rename_i x y
              cases h1' : O.fcmp .oeq y bitsZeroF32 <;> simp [h1']
          · rfl
        · split
          · rename_i hEq
            subst hEq
            simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary]
            cases ha : evalSymS O mm env irE scAt _ <;> cases hb : evalSymS O mm env irE scAt _ <;>
              try rfl
            · rename_i x y
              cases h1' : O.fcmp .oeq y bitsZeroF32 <;> simp [h1']
            · rename_i x y
              cases h1' : O.fcmp .oeq y bitsZeroF32 <;> simp [h1']
            · rename_i x y
              cases h1' : O.fcmp .oeq y bitsZeroF32 <;> simp [h1']
            · rename_i x y
              cases h1' : O.fcmp .oeq y bitsZeroF32 <;> simp [h1']
            · rename_i x y
              cases h1' : O.fcmp .oeq y bitsZeroF32 <;> simp [h1']
          · rfl
        · rfl
      · rfl
  · rfl

-- ============================================================================
-- Certified Packed Interval Transfer (`[lb, ubLe1]`, `R-VERIF-28.2`, `28.4`)
-- ============================================================================

/-- Packed 4-bit interval code:
    - bits 0..1 (`c &&& 3`, clamped to `0..2`): `0 = unknown`, `1 = >= 0.0f`, `2 = >= 1.0e-6f`
    - bit 2 (`(c &&& 4) != 0`): `true = <= 1.0f`
    - bit 3 (`(c &&& 8) != 0`): `true = finite and |x| >= 1.0e-3f` -/
def vlkLb (c : Nat) : Nat := min 2 (c &&& 3)

def vlkUbLe1 (c : Nat) : Bool := (c &&& 4) != 0

def vlkAbsGe1e3 (c : Nat) : Bool := (c &&& 8) != 0

def mkVlk (lb : Nat) (ubLe1 : Bool) (absGe1e3 : Bool := false) : Nat :=
  min 2 lb ||| (if ubLe1 then 4 else 0) ||| (if absGe1e3 then 8 else 0)

def vlkJoin (a b : Nat) : Nat :=
  mkVlk (min (vlkLb a) (vlkLb b)) (vlkUbLe1 a && vlkUbLe1 b) (vlkAbsGe1e3 a && vlkAbsGe1e3 b)

def vlkCovers (have_ req : Nat) : Bool :=
  decide (vlkLb have_ ≥ vlkLb req) &&
  (!vlkUbLe1 req || vlkUbLe1 have_) &&
  (!vlkAbsGe1e3 req || vlkAbsGe1e3 have_)

theorem vlkLb_le_two (c : Nat) : vlkLb c ≤ 2 := by
  unfold vlkLb; exact Nat.min_le_left _ _

theorem vlkLb_mkVlk (lb : Nat) (ub ag : Bool) :
    vlkLb (mkVlk lb ub ag) = min 2 lb := by
  unfold vlkLb mkVlk
  have h : ∀ l : Fin 3, ∀ u a : Bool,
      min 2 (((l.val ||| (if u then 4 else 0)) ||| (if a then 8 else 0)) &&& 3) = l.val := by
    decide
  have hl : min 2 lb < 3 := by omega
  simpa using h ⟨min 2 lb, hl⟩ ub ag

theorem vlkUbLe1_mkVlk (lb : Nat) (ub ag : Bool) :
    vlkUbLe1 (mkVlk lb ub ag) = ub := by
  unfold vlkUbLe1 mkVlk
  have h : ∀ l : Fin 3, ∀ u a : Bool,
      ((((l.val ||| (if u then 4 else 0)) ||| (if a then 8 else 0)) &&& 4) != 0) = u := by
    decide
  have hl : min 2 lb < 3 := by omega
  simpa using h ⟨min 2 lb, hl⟩ ub ag

theorem vlkAbsGe1e3_mkVlk (lb : Nat) (ub ag : Bool) :
    vlkAbsGe1e3 (mkVlk lb ub ag) = ag := by
  unfold vlkAbsGe1e3 mkVlk
  have h : ∀ l : Fin 3, ∀ u a : Bool,
      ((((l.val ||| (if u then 4 else 0)) ||| (if a then 8 else 0)) &&& 8) != 0) = a := by
    decide
  have hl : min 2 lb < 3 := by omega
  simpa using h ⟨min 2 lb, hl⟩ ub ag

theorem vlkLb_vlkJoin (a b : Nat) : vlkLb (vlkJoin a b) = min (vlkLb a) (vlkLb b) := by
  unfold vlkJoin
  rw [vlkLb_mkVlk]
  have := vlkLb_le_two a; have := vlkLb_le_two b
  omega

theorem vlkUbLe1_vlkJoin (a b : Nat) : vlkUbLe1 (vlkJoin a b) = (vlkUbLe1 a && vlkUbLe1 b) := by
  unfold vlkJoin
  rw [vlkUbLe1_mkVlk]

theorem vlkAbsGe1e3_vlkJoin (a b : Nat) :
    vlkAbsGe1e3 (vlkJoin a b) = (vlkAbsGe1e3 a && vlkAbsGe1e3 b) := by
  unfold vlkJoin
  rw [vlkAbsGe1e3_mkVlk]

theorem vlkCovers_iff (have_ req : Nat) :
    vlkCovers have_ req = true ↔
      vlkLb have_ ≥ vlkLb req ∧
      (vlkUbLe1 req = true → vlkUbLe1 have_ = true) ∧
      (vlkAbsGe1e3 req = true → vlkAbsGe1e3 have_ = true) := by
  unfold vlkCovers
  cases h1 : vlkUbLe1 req <;> cases h2 : vlkUbLe1 have_ <;>
    cases h3 : vlkAbsGe1e3 req <;> cases h4 : vlkAbsGe1e3 have_ <;> simp

theorem vlkCovers_zero (have_ : Nat) : vlkCovers have_ 0 = true := by
  rw [vlkCovers_iff]
  simp [vlkLb, vlkUbLe1, vlkAbsGe1e3]

theorem vlkCovers_refl (c : Nat) : vlkCovers c c = true := by
  rw [vlkCovers_iff]
  exact ⟨Nat.le_refl _, fun h => h, fun h => h⟩

theorem vlkCovers_trans {a b c : Nat} (hab : vlkCovers a b = true) (hbc : vlkCovers b c = true) :
    vlkCovers a c = true := by
  rw [vlkCovers_iff] at hab hbc ⊢
  exact ⟨Nat.le_trans hbc.1 hab.1, fun hu => hab.2.1 (hbc.2.1 hu),
         fun ha => hab.2.2 (hbc.2.2 ha)⟩

/-- Cross-block packed interval hypothesis on IR variable lanes. -/
def vlkSound (O : ExtOracle) (irE : Nat → VecVal) (vlk : Nat → Nat → Nat) : Prop :=
  ∀ id lane,
    (vlkLb (vlk id lane) ≥ 1 →
      match (irE id).getD lane .vUndef with | .vF32 x => O.isNonNeg x = true | _ => True) ∧
    (vlkLb (vlk id lane) ≥ 2 →
      match (irE id).getD lane .vUndef with | .vF32 x => O.isGe1e6 x = true | _ => True) ∧
    (vlkUbLe1 (vlk id lane) = true →
      match (irE id).getD lane .vUndef with | .vF32 x => O.isLeOne x = true | _ => True) ∧
    (vlkAbsGe1e3 (vlk id lane) = true →
      match (irE id).getD lane .vUndef with | .vF32 x => f32BitsAbsGe1e3 x = true | _ => True)

/-- Returns a packed 4-bit interval code (`mkVlk lb ubLe1 absGe1e3`) for `s`. -/
def certInterval (vlk : Nat → Nat → Nat) : SymS → Nat
  | .leaf (.f32 b) =>
    mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0) (f32BitsLe1 b)
      (f32BitsAbsGe1e3 b)
  | .leaf (.var id lane) =>
    mkVlk (vlkLb (vlk id lane)) (vlkUbLe1 (vlk id lane)) (vlkAbsGe1e3 (vlk id lane))
  | .un .fneg x => mkVlk 0 false (vlkAbsGe1e3 (certInterval vlk x))
  | .un .fsat _ | .un .ffrc _ => mkVlk 1 true
  | .un .fabs x => mkVlk 1 false (vlkAbsGe1e3 (certInterval vlk x))
  | .un .fexp2 _ | .un .fexp _ => mkVlk 1 false
  | .un .fsqrt x => mkVlk (if vlkLb (certInterval vlk x) ≥ 1 then 1 else 0) false
  | .un .frsq x | .un .rsqStrict x | .un .rcpStrict x => mkVlk (if vlkLb (certInterval vlk x) == 2 then 1 else 0) false
  | .bin .slt _ _ | .bin .sge _ _ => mkVlk 1 true
  | .bin (.fbin .mul _) a b =>
    let ia := certInterval vlk a
    let ib := certInterval vlk b
    let lb := if a = b || (vlkLb ia ≥ 1 && vlkLb ib ≥ 1) then 1 else 0
    let ub := vlkLb ia ≥ 1 && vlkUbLe1 ia && vlkLb ib ≥ 1 && vlkUbLe1 ib
    mkVlk lb ub
  | .bin (.fbin .add _) a b =>
    let la := vlkLb (certInterval vlk a)
    let lb := vlkLb (certInterval vlk b)
    if (la == 2 && lb ≥ 1) || (la ≥ 1 && lb == 2) then mkVlk 2 false
    else if la ≥ 1 && lb ≥ 1 then mkVlk 1 false
    else 0
  | .bin (.fbin .sub _) a b =>
    if a = sF32 bitsOneF32 then
      let ib := certInterval vlk b
      mkVlk (if vlkUbLe1 ib then 1 else 0) (vlkLb ib ≥ 1)
    else 0
  | .bin .fmin a b =>
    let ia := certInterval vlk a
    let ib := certInterval vlk b
    mkVlk (min (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia || vlkUbLe1 ib)
  | .bin .fmax a b =>
    let ia := certInterval vlk a
    let ib := certInterval vlk b
    mkVlk (max (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia && vlkUbLe1 ib)
  | .bin .pow _ _ => mkVlk 1 false
  | .tri .fma a b c =>
    let lc := vlkLb (certInterval vlk c)
    let pos := a = b || (vlkLb (certInterval vlk a) ≥ 1 && vlkLb (certInterval vlk b) ≥ 1)
    if lc == 2 then (if pos then mkVlk 2 false else 0)
    else if lc ≥ 1 then (if pos then mkVlk 1 false else 0)
    else 0
  | .tri .lrp t b c =>
    let it := certInterval vlk t
    if vlkLb it ≥ 1 && vlkUbLe1 it then
      let j := vlkJoin (certInterval vlk b) (certInterval vlk c)
      mkVlk (vlkLb j) (vlkUbLe1 j)
    else 0
  | .tri .select _ t f | .tri .cmp _ t f | .tri .cnd _ t f =>
    vlkJoin (certInterval vlk t) (certInterval vlk f)
  | .dot2 a0 a1 b0 b1 =>
    if a0 = b0 && a1 = b1 then
      let hasGe := vlkAbsGe1e3 (certInterval vlk a0) || vlkAbsGe1e3 (certInterval vlk a1)
      mkVlk (if hasGe then 2 else 1) false
    else 0
  | .dot3 a0 a1 a2 b0 b1 b2 =>
    if a0 = b0 && a1 = b1 && a2 = b2 then
      let hasGe := vlkAbsGe1e3 (certInterval vlk a0) || vlkAbsGe1e3 (certInterval vlk a1) ||
                   vlkAbsGe1e3 (certInterval vlk a2)
      mkVlk (if hasGe then 2 else 1) false
    else 0
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3 =>
    if a0 = b0 && a1 = b1 && a2 = b2 && a3 = b3 then
      let hasGe := vlkAbsGe1e3 (certInterval vlk a0) || vlkAbsGe1e3 (certInterval vlk a1) ||
                   vlkAbsGe1e3 (certInterval vlk a2) || vlkAbsGe1e3 (certInterval vlk a3)
      mkVlk (if hasGe then 2 else 1) false
    else 0
  | _ => 0

def certLowerKind (vlk : Nat → Nat → Nat) (s : SymS) : Nat := vlkLb (certInterval vlk s)
def certLeOne (vlk : Nat → Nat → Nat) (s : SymS) : Bool := vlkUbLe1 (certInterval vlk s)
def certNonNeg (vlk : Nat → Nat → Nat) (s : SymS) : Bool := certLowerKind vlk s ≥ 1
def certLowerBoundGe1e6 (vlk : Nat → Nat → Nat) (s : SymS) : Bool := certLowerKind vlk s == 2

theorem certLowerKind_le_two (vlk : Nat → Nat → Nat) (s : SymS) : certLowerKind vlk s ≤ 2 :=
  vlkLb_le_two (certInterval vlk s)

theorem certInterval_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) :
    ∀ (s : SymS) (x : F32Bits),
      evalSymS O mm env irE scAt s = .vF32 x →
      (vlkLb (certInterval vlk s) ≥ 1 → O.isNonNeg x = true) ∧
      (vlkLb (certInterval vlk s) = 2 → O.isGe1e6 x = true) ∧
      (vlkUbLe1 (certInterval vlk s) = true → O.isLeOne x = true) ∧
      (vlkAbsGe1e3 (certInterval vlk s) = true → f32BitsAbsGe1e3 x = true)
  | .leaf l, x, he => by
    cases l with
    | f32 b =>
      simp only [evalSymS, evalSymLeaf, SVal.vF32.injEq] at he
      subst he
      unfold certInterval
      rw [vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      refine ⟨?_, ?_, fun h => hL.isLeOne_const b h, fun h => h⟩
      · intro h
        by_cases h2 : f32BitsGe1e6 b = true
        · exact hL.isGe1e6_imp_nonNeg b (hL.isGe1e6_const b h2)
        · by_cases h1 : f32BitsGe0 b = true
          · exact hL.isNonNeg_const b h1
          · simp [h2, h1] at h
      · intro h
        by_cases h2 : f32BitsGe1e6 b = true
        · exact hL.isGe1e6_const b h2
        · by_cases h1 : f32BitsGe0 b = true <;> simp [h2, h1] at h
    | var id lane =>
      simp only [evalSymS, evalSymLeaf] at he
      have hv := hVlk id lane
      unfold certInterval
      rw [vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      have hmin : min 2 (vlkLb (vlk id lane)) = vlkLb (vlk id lane) :=
        Nat.min_eq_right (vlkLb_le_two _)
      rw [hmin]
      refine ⟨fun h => by have := hv.1 h; rwa [he] at this,
              fun h => by have := hv.2.1 (by omega); rwa [he] at this,
              fun h => by have := hv.2.2.1 h; rwa [he] at this,
              fun h => by have := hv.2.2.2 h; rwa [he] at this⟩
    | _ =>
      simp [certInterval, vlkLb, vlkUbLe1, vlkAbsGe1e3]
  | .un op a, x, he => by
    cases op with
    | fneg =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      have iha := (certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha).2.2.2
      exact ⟨fun h => by omega, fun h => by omega, fun h => False.elim (Bool.false_ne_true h),
             fun h => hL.fneg_absGe1e3 _ (iha h)⟩
    | fabs =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      have iha := (certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha).2.2.2
      exact ⟨fun _ => hL.isNonNeg_abs _, fun h => by omega, fun h => False.elim (Bool.false_ne_true h),
             fun h => hL.fabs_absGe1e3 _ (iha h)⟩
    | fsqrt =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      have iha := (certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha).1
      refine ⟨fun h => ?_, fun h => ?_, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
      · split at h
        · rename_i hge; exact hL.isNonNeg_sqrt _ (iha hge)
        · omega
      · split at h <;> omega
    | frsq =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      have iha := (certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha).2.1
      refine ⟨fun h => ?_, fun h => ?_, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
      · split at h
        · rename_i hge; exact hL.isNonNeg_rsq _ (iha (beq_iff_eq.mp hge))
        · omega
      · split at h <;> omega
    | fexp2 =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_exp2 _, fun h => by omega, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
    | fexp =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_exp _, fun h => by omega, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
    | ffrc =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_frc _, fun h => by omega, fun _ => hL.isLeOne_frc _, fun h => False.elim (Bool.false_ne_true h)⟩
    | fsat =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_sat _, fun h => by omega, fun _ => hL.isLeOne_sat _, fun h => False.elim (Bool.false_ne_true h)⟩
    | rcpStrict =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      have iha := (certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha).2.1
      refine ⟨fun h => ?_, fun h => ?_, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
      · split at h
        · rename_i hge; exact hL.isNonNeg_rcpStrict _ (iha (beq_iff_eq.mp hge))
        · omega
      · split at h <;> omega
    | rsqStrict =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      rename_i va
      have iha := (certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha).2.1
      refine ⟨fun h => ?_, fun h => ?_, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
      · split at h
        · rename_i hge
          have hge' : O.isGe1e6 va = true := iha (beq_iff_eq.mp hge)
          rw [← hL.fast_rsq_ge1e6 va hge']
          exact hL.isNonNeg_rsq _ hge'
        · omega
      · split at h <;> omega
    | _ => simp [certInterval, vlkLb, vlkUbLe1, vlkAbsGe1e3]
  | .bin op a b, x, he => by
    cases op with
    | fbin fop fm =>
      cases fop with
      | add =>
        simp only [certInterval]
        simp only [evalSymS, evalSymBinary] at he
        cases ha : evalSymS O mm env irE scAt a <;>
        cases hb : evalSymS O mm env irE scAt b <;>
          rw [ha, hb] at he <;> cases he
        rename_i ba bb
        have iha := certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha
        have ihb := certInterval_sound O hL mm env irE scAt vlk hVlk b _ hb
        by_cases h2 : ((vlkLb (certInterval vlk a) == 2 && decide (vlkLb (certInterval vlk b) ≥ 1)) ||
                       (decide (vlkLb (certInterval vlk a) ≥ 1) && vlkLb (certInterval vlk b) == 2)) = true
        · simp only [h2, ↓reduceIte, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
          have hge : O.isGe1e6 (O.fbin .add fm ba bb) = true := by
            simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h2
            rcases h2 with ⟨ha2, hb1⟩ | ⟨ha1, hb2⟩
            · exact hL.isGe1e6_add_left fm _ _ (iha.2.1 ha2) (ihb.1 hb1)
            · exact hL.isGe1e6_add_right fm _ _ (iha.1 ha1) (ihb.2.1 hb2)
          exact ⟨fun _ => hL.isGe1e6_imp_nonNeg _ hge, fun _ => hge, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
        · simp only [h2, Bool.false_eq_true, ↓reduceIte]
          by_cases h1 : (decide (vlkLb (certInterval vlk a) ≥ 1) && decide (vlkLb (certInterval vlk b) ≥ 1)) = true
          · simp only [h1, ↓reduceIte, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
            simp only [Bool.and_eq_true, decide_eq_true_eq] at h1
            exact ⟨fun _ => hL.isNonNeg_add fm _ _ (iha.1 h1.1) (ihb.1 h1.2),
                   fun h => by omega, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
          · simp only [h1, Bool.false_eq_true, ↓reduceIte]
            exact ⟨fun h => by simp [vlkLb] at h, fun h => by simp [vlkLb] at h,
                   fun h => by simp [vlkUbLe1] at h, fun h => by simp [vlkAbsGe1e3] at h⟩
      | sub =>
        simp only [certInterval]
        by_cases ha1 : a = sF32 bitsOneF32
        · subst ha1
          simp only [↓reduceIte, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
          simp only [evalSymS, evalSymLeaf, evalSymBinary] at he
          cases hb : evalSymS O mm env irE scAt b <;> rw [hb] at he <;> cases he
          have ihb := certInterval_sound O hL mm env irE scAt vlk hVlk b _ hb
          refine ⟨fun h => ?_, fun h => ?_, fun h => ?_, fun h => by cases h⟩
          · split at h
            · rename_i hu; exact hL.isNonNeg_one_sub_leOne fm _ (ihb.2.2.1 hu)
            · omega
          · split at h <;> omega
          · exact hL.isLeOne_one_sub_nonNeg fm _ (ihb.1 (of_decide_eq_true h))
        · simp only [ha1, ↓reduceIte]
          exact ⟨fun h => by simp [vlkLb] at h, fun h => by simp [vlkLb] at h,
                 fun h => by simp [vlkUbLe1] at h, fun h => by simp [vlkAbsGe1e3] at h⟩
      | mul =>
        simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
        simp only [evalSymS, evalSymBinary] at he
        cases ha : evalSymS O mm env irE scAt a <;>
        cases hb : evalSymS O mm env irE scAt b <;>
          rw [ha, hb] at he <;> cases he
        have iha := certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha
        have ihb := certInterval_sound O hL mm env irE scAt vlk hVlk b _ hb
        refine ⟨fun h => ?_, fun h => ?_, fun h => ?_, fun h => by cases h⟩
        · by_cases heq : a = b
          · subst heq; rw [ha] at hb; cases hb
            exact hL.isNonNeg_mul_self fm _
          · by_cases h1 : (decide (vlkLb (certInterval vlk a) ≥ 1) && decide (vlkLb (certInterval vlk b) ≥ 1)) = true
            · simp only [Bool.and_eq_true, decide_eq_true_eq] at h1
              exact hL.isNonNeg_mul fm _ _ (iha.1 h1.1) (ihb.1 h1.2)
            · simp [heq, h1] at h
        · split at h <;> omega
        · simp only [Bool.and_eq_true, decide_eq_true_eq] at h
          rcases h with ⟨⟨⟨ha1, hau⟩, hb1⟩, hbu⟩
          exact hL.isLeOne_mul_unit01 fm _ _ (iha.1 ha1) (iha.2.2.1 hau) (ihb.1 hb1) (ihb.2.2.1 hbu)
      | div => simp [certInterval, vlkLb, vlkUbLe1, vlkAbsGe1e3]
    | fmin =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymBinary] at he
      cases ha : evalSymS O mm env irE scAt a <;>
      cases hb : evalSymS O mm env irE scAt b <;>
        rw [ha, hb] at he <;> cases he
      have iha := certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha
      have ihb := certInterval_sound O hL mm env irE scAt vlk hVlk b _ hb
      have hleA := vlkLb_le_two (certInterval vlk a)
      have hleB := vlkLb_le_two (certInterval vlk b)
      refine ⟨fun h => hL.isNonNeg_min _ _ (iha.1 (by omega)) (ihb.1 (by omega)),
              fun h => hL.isGe1e6_min _ _ (iha.2.1 (by omega)) (ihb.2.1 (by omega)),
              fun h => ?_, fun h => by cases h⟩
      simp only [Bool.or_eq_true] at h
      rcases h with hu | hu
      · exact hL.isLeOne_min_left _ _ (iha.2.2.1 hu)
      · exact hL.isLeOne_min_right _ _ (ihb.2.2.1 hu)
    | fmax =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymBinary] at he
      cases ha : evalSymS O mm env irE scAt a <;>
      cases hb : evalSymS O mm env irE scAt b <;>
        rw [ha, hb] at he <;> cases he
      have iha := certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha
      have ihb := certInterval_sound O hL mm env irE scAt vlk hVlk b _ hb
      have hleA := vlkLb_le_two (certInterval vlk a)
      have hleB := vlkLb_le_two (certInterval vlk b)
      refine ⟨fun h => ?_, fun h => ?_, fun h => ?_, fun h => by cases h⟩
      · by_cases hle : vlkLb (certInterval vlk a) ≤ vlkLb (certInterval vlk b)
        · exact hL.isNonNeg_max_right _ _ (ihb.1 (by omega))
        · exact hL.isNonNeg_max_left _ _ (iha.1 (by omega))
      · by_cases hle : vlkLb (certInterval vlk a) ≤ vlkLb (certInterval vlk b)
        · exact hL.isGe1e6_max_right _ _ (ihb.2.1 (by omega))
        · exact hL.isGe1e6_max_left _ _ (iha.2.1 (by omega))
      · simp only [Bool.and_eq_true] at h
        exact hL.isLeOne_max _ _ (iha.2.2.1 h.1) (ihb.2.2.1 h.2)
    | pow =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymBinary] at he
      cases hb : evalSymS O mm env irE scAt b <;> rw [hb] at he <;> try cases he
      rename_i bb
      by_cases hz : O.fcmp .oeq bb bitsZeroF32 = true
      · simp only [hz, ↓reduceIte, SVal.vF32.injEq] at he; subst he
        exact ⟨fun _ => hL.isNonNeg_const bitsOneF32 (by decide), fun h => by omega,
               fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
      · simp only [hz] at he
        cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
        simp only [ExtOracle.powD3d9, hz]
        exact ⟨fun _ => hL.isNonNeg_exp2 _, fun h => by omega, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
    | slt =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymBinary, ExtOracle.sltD3d9] at he
      cases ha : evalSymS O mm env irE scAt a <;>
      cases hb : evalSymS O mm env irE scAt b <;>
        rw [ha, hb] at he <;> cases he
      split
      · exact ⟨fun _ => hL.isNonNeg_const bitsOneF32 (by decide), fun h => by omega,
               fun _ => hL.isLeOne_const bitsOneF32 (by decide), fun h => by cases h⟩
      · exact ⟨fun _ => hL.isNonNeg_const bitsZeroF32 (by decide), fun h => by omega,
               fun _ => hL.isLeOne_const bitsZeroF32 (by decide), fun h => by cases h⟩
    | sge =>
      simp only [certInterval, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [evalSymS, evalSymBinary, ExtOracle.sgeD3d9] at he
      cases ha : evalSymS O mm env irE scAt a <;>
      cases hb : evalSymS O mm env irE scAt b <;>
        rw [ha, hb] at he <;> cases he
      split
      · exact ⟨fun _ => hL.isNonNeg_const bitsOneF32 (by decide), fun h => by omega,
               fun _ => hL.isLeOne_const bitsOneF32 (by decide), fun h => by cases h⟩
      · exact ⟨fun _ => hL.isNonNeg_const bitsZeroF32 (by decide), fun h => by omega,
               fun _ => hL.isLeOne_const bitsZeroF32 (by decide), fun h => by cases h⟩
    | _ => simp [certInterval, vlkLb, vlkUbLe1, vlkAbsGe1e3]
  | .tri op a b c, x, he => by
    cases op with
    | fma =>
      simp only [certInterval]
      simp only [evalSymS, evalSymTernary] at he
      cases ha : evalSymS O mm env irE scAt a <;>
      cases hb : evalSymS O mm env irE scAt b <;>
      cases hc : evalSymS O mm env irE scAt c <;>
        rw [ha, hb, hc] at he <;> cases he
      rename_i ba bb bc
      have iha := (certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha).1
      have ihb := (certInterval_sound O hL mm env irE scAt vlk hVlk b _ hb).1
      have ihc := certInterval_sound O hL mm env irE scAt vlk hVlk c _ hc
      by_cases hc2 : vlkLb (certInterval vlk c) = 2
      · simp only [hc2, beq_self_eq_true, ↓reduceIte]
        by_cases hpos : (decide (a = b) || (decide (vlkLb (certInterval vlk a) ≥ 1) && decide (vlkLb (certInterval vlk b) ≥ 1))) = true
        · simp only [hpos, ↓reduceIte, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
          have hge : O.isGe1e6 (O.fma ba bb bc) = true := by
            simp only [Bool.or_eq_true, Bool.and_eq_true, decide_eq_true_eq] at hpos
            rcases hpos with rfl | ⟨ha1, hb1⟩
            · rw [ha] at hb; cases hb; exact hL.isGe1e6_fma_self _ _ (ihc.2.1 hc2)
            · exact hL.isGe1e6_fma_ge _ _ _ (iha ha1) (ihb hb1) (ihc.2.1 hc2)
          exact ⟨fun _ => hL.isGe1e6_imp_nonNeg _ hge, fun _ => hge, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
        · simp only [hpos, Bool.false_eq_true, ↓reduceIte]
          exact ⟨fun h => by simp [vlkLb] at h, fun h => by simp [vlkLb] at h,
                 fun h => by simp [vlkUbLe1] at h, fun h => by simp [vlkAbsGe1e3] at h⟩
      · have hne2 : (vlkLb (certInterval vlk c) == 2) = false := beq_false_of_ne hc2
        simp only [hne2, Bool.false_eq_true, ↓reduceIte]
        by_cases hc1 : vlkLb (certInterval vlk c) ≥ 1
        · simp only [hc1, ↓reduceIte]
          by_cases hpos : (decide (a = b) || (decide (vlkLb (certInterval vlk a) ≥ 1) && decide (vlkLb (certInterval vlk b) ≥ 1))) = true
          · simp only [hpos, ↓reduceIte, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
            have hnn : O.isNonNeg (O.fma ba bb bc) = true := by
              simp only [Bool.or_eq_true, Bool.and_eq_true, decide_eq_true_eq] at hpos
              rcases hpos with rfl | ⟨ha1, hb1⟩
              · rw [ha] at hb; cases hb; exact hL.isNonNeg_fma_self _ _ (ihc.1 hc1)
              · exact hL.isNonNeg_fma_ge _ _ _ (iha ha1) (ihb hb1) (ihc.1 hc1)
            exact ⟨fun _ => hnn, fun h => by omega, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
          · simp only [hpos, Bool.false_eq_true, ↓reduceIte]
            exact ⟨fun h => by simp [vlkLb] at h, fun h => by simp [vlkLb] at h,
                   fun h => by simp [vlkUbLe1] at h, fun h => by simp [vlkAbsGe1e3] at h⟩
        · simp only [hc1, ↓reduceIte]
          exact ⟨fun h => by simp [vlkLb] at h, fun h => by simp [vlkLb] at h,
                 fun h => by simp [vlkUbLe1] at h, fun h => by simp [vlkAbsGe1e3] at h⟩
    | lrp =>
      simp only [certInterval]
      have hleB := vlkLb_le_two (certInterval vlk b)
      have hleC := vlkLb_le_two (certInterval vlk c)
      simp only [evalSymS, evalSymTernary] at he
      cases ha : evalSymS O mm env irE scAt a <;>
      cases hb : evalSymS O mm env irE scAt b <;>
      cases hc : evalSymS O mm env irE scAt c <;>
        rw [ha, hb, hc] at he <;> cases he
      have iha := certInterval_sound O hL mm env irE scAt vlk hVlk a _ ha
      have ihb := certInterval_sound O hL mm env irE scAt vlk hVlk b _ hb
      have ihc := certInterval_sound O hL mm env irE scAt vlk hVlk c _ hc
      by_cases ht : (decide (vlkLb (certInterval vlk a) ≥ 1) && vlkUbLe1 (certInterval vlk a)) = true
      · simp only [ht, ↓reduceIte, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk,
                   vlkLb_vlkJoin, vlkUbLe1_vlkJoin]
        simp only [Bool.and_eq_true, decide_eq_true_eq] at ht
        have ht0 := iha.1 ht.1
        have ht1 := iha.2.2.1 ht.2
        have hminL : min 2 (min (vlkLb (certInterval vlk b)) (vlkLb (certInterval vlk c))) =
                     min (vlkLb (certInterval vlk b)) (vlkLb (certInterval vlk c)) := by omega
        rw [hminL]
        refine ⟨fun h => hL.isNonNeg_lrp _ _ _ _ ht0 ht1 (ihb.1 (by omega)) (ihc.1 (by omega)),
                fun h => hL.isGe1e6_lrp _ _ _ _ ht0 ht1 (ihb.2.1 (by omega)) (ihc.2.1 (by omega)),
                fun h => by
                  simp only [Bool.and_eq_true] at h
                  exact hL.isLeOne_lrp _ _ _ _ ht0 ht1 (ihb.2.2.1 h.1) (ihc.2.2.1 h.2),
                fun h => by cases h⟩
      · simp only [ht, Bool.false_eq_true, ↓reduceIte]
        exact ⟨fun h => by simp [vlkLb] at h, fun h => by simp [vlkLb] at h,
               fun h => by simp [vlkUbLe1] at h, fun h => by simp [vlkAbsGe1e3] at h⟩
    | cmp =>
      simp only [certInterval, vlkLb_vlkJoin, vlkUbLe1_vlkJoin, vlkAbsGe1e3_vlkJoin]
      have hleB := vlkLb_le_two (certInterval vlk b)
      have hleC := vlkLb_le_two (certInterval vlk c)
      simp only [evalSymS, evalSymTernary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> dsimp only at he <;> try cases he
      split at he
      · have ihb := certInterval_sound O hL mm env irE scAt vlk hVlk b x he
        exact ⟨fun h => ihb.1 (by omega), fun h => ihb.2.1 (by omega),
               fun h => ihb.2.2.1 ((Bool.and_eq_true _ _ |>.mp h).1),
               fun h => ihb.2.2.2 ((Bool.and_eq_true _ _ |>.mp h).1)⟩
      · have ihc := certInterval_sound O hL mm env irE scAt vlk hVlk c x he
        exact ⟨fun h => ihc.1 (by omega), fun h => ihc.2.1 (by omega),
               fun h => ihc.2.2.1 ((Bool.and_eq_true _ _ |>.mp h).2),
               fun h => ihc.2.2.2 ((Bool.and_eq_true _ _ |>.mp h).2)⟩
    | cnd =>
      simp only [certInterval, vlkLb_vlkJoin, vlkUbLe1_vlkJoin, vlkAbsGe1e3_vlkJoin]
      have hleB := vlkLb_le_two (certInterval vlk b)
      have hleC := vlkLb_le_two (certInterval vlk c)
      simp only [evalSymS, evalSymTernary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> dsimp only at he <;> try cases he
      split at he
      · have ihb := certInterval_sound O hL mm env irE scAt vlk hVlk b x he
        exact ⟨fun h => ihb.1 (by omega), fun h => ihb.2.1 (by omega),
               fun h => ihb.2.2.1 ((Bool.and_eq_true _ _ |>.mp h).1),
               fun h => ihb.2.2.2 ((Bool.and_eq_true _ _ |>.mp h).1)⟩
      · have ihc := certInterval_sound O hL mm env irE scAt vlk hVlk c x he
        exact ⟨fun h => ihc.1 (by omega), fun h => ihc.2.1 (by omega),
               fun h => ihc.2.2.1 ((Bool.and_eq_true _ _ |>.mp h).2),
               fun h => ihc.2.2.2 ((Bool.and_eq_true _ _ |>.mp h).2)⟩
    | select =>
      simp only [certInterval, vlkLb_vlkJoin, vlkUbLe1_vlkJoin, vlkAbsGe1e3_vlkJoin]
      have hleB := vlkLb_le_two (certInterval vlk b)
      have hleC := vlkLb_le_two (certInterval vlk c)
      simp only [evalSymS, evalSymTernary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> try cases he
      rename_i bv
      cases bv
      · have ihc := certInterval_sound O hL mm env irE scAt vlk hVlk c x he
        exact ⟨fun h => ihc.1 (by omega), fun h => ihc.2.1 (by omega),
               fun h => ihc.2.2.1 ((Bool.and_eq_true _ _ |>.mp h).2),
               fun h => ihc.2.2.2 ((Bool.and_eq_true _ _ |>.mp h).2)⟩
      · have ihb := certInterval_sound O hL mm env irE scAt vlk hVlk b x he
        exact ⟨fun h => ihb.1 (by omega), fun h => ihb.2.1 (by omega),
               fun h => ihb.2.2.1 ((Bool.and_eq_true _ _ |>.mp h).1),
               fun h => ihb.2.2.2 ((Bool.and_eq_true _ _ |>.mp h).1)⟩
    | fma16 | lrp16 | cmp16 | cnd16 =>
      simp [certInterval, vlkLb, vlkUbLe1, vlkAbsGe1e3]
  | .dot2 a0 a1 b0 b1, x, he => by
    simp only [certInterval]
    by_cases h : (a0 = b0 && a1 = b1) = true
    · simp only [h, ↓reduceIte, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [Bool.and_eq_true, decide_eq_true_eq] at h
      rcases h with ⟨rfl, rfl⟩
      simp only [evalSymS] at he
      cases h0 : evalSymS O mm env irE scAt a0 <;>
      cases h1 : evalSymS O mm env irE scAt a1 <;>
        rw [h0, h1] at he <;> cases he
      have ih0 := (certInterval_sound O hL mm env irE scAt vlk hVlk a0 _ h0).2.2.2
      have ih1 := (certInterval_sound O hL mm env irE scAt vlk hVlk a1 _ h1).2.2.2
      refine ⟨fun _ => hL.isNonNeg_dot2_self _ _, ?_, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
      intro hge
      by_cases hc : (vlkAbsGe1e3 (certInterval vlk a0) || vlkAbsGe1e3 (certInterval vlk a1)) = true
      · simp only [Bool.or_eq_true] at hc
        apply hL.isGe1e6_dot2_self
        rcases hc with c0 | c1
        · exact Or.inl (ih0 c0)
        · exact Or.inr (ih1 c1)
      · simp [hc] at hge
    · simp only [h, Bool.false_eq_true, ↓reduceIte]
      exact ⟨fun h => by simp [vlkLb] at h, fun h => by simp [vlkLb] at h,
             fun h => by simp [vlkUbLe1] at h, fun h => by simp [vlkAbsGe1e3] at h⟩
  | .dot3 a0 a1 a2 b0 b1 b2, x, he => by
    simp only [certInterval]
    by_cases h : (a0 = b0 && a1 = b1 && a2 = b2) = true
    · simp only [h, ↓reduceIte, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [Bool.and_eq_true, decide_eq_true_eq] at h
      rcases h with ⟨⟨rfl, rfl⟩, rfl⟩
      simp only [evalSymS] at he
      cases h0 : evalSymS O mm env irE scAt a0 <;>
      cases h1 : evalSymS O mm env irE scAt a1 <;>
      cases h2 : evalSymS O mm env irE scAt a2 <;>
        rw [h0, h1, h2] at he <;> cases he
      have ih0 := (certInterval_sound O hL mm env irE scAt vlk hVlk a0 _ h0).2.2.2
      have ih1 := (certInterval_sound O hL mm env irE scAt vlk hVlk a1 _ h1).2.2.2
      have ih2 := (certInterval_sound O hL mm env irE scAt vlk hVlk a2 _ h2).2.2.2
      refine ⟨fun _ => hL.isNonNeg_dot3_self _ _ _, ?_, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
      intro hge
      by_cases hc : (vlkAbsGe1e3 (certInterval vlk a0) || vlkAbsGe1e3 (certInterval vlk a1) ||
                     vlkAbsGe1e3 (certInterval vlk a2)) = true
      · simp only [Bool.or_eq_true] at hc
        apply hL.isGe1e6_dot3_self
        rcases hc with (c0 | c1) | c2
        · exact Or.inl (ih0 c0)
        · exact Or.inr (Or.inl (ih1 c1))
        · exact Or.inr (Or.inr (ih2 c2))
      · simp [hc] at hge
    · simp only [h, Bool.false_eq_true, ↓reduceIte]
      exact ⟨fun h => by simp [vlkLb] at h, fun h => by simp [vlkLb] at h,
             fun h => by simp [vlkUbLe1] at h, fun h => by simp [vlkAbsGe1e3] at h⟩
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3, x, he => by
    simp only [certInterval]
    by_cases h : (a0 = b0 && a1 = b1 && a2 = b2 && a3 = b3) = true
    · simp only [h, ↓reduceIte, vlkLb_mkVlk, vlkUbLe1_mkVlk, vlkAbsGe1e3_mkVlk]
      simp only [Bool.and_eq_true, decide_eq_true_eq] at h
      rcases h with ⟨⟨⟨rfl, rfl⟩, rfl⟩, rfl⟩
      simp only [evalSymS] at he
      cases h0 : evalSymS O mm env irE scAt a0 <;>
      cases h1 : evalSymS O mm env irE scAt a1 <;>
      cases h2 : evalSymS O mm env irE scAt a2 <;>
      cases h3 : evalSymS O mm env irE scAt a3 <;>
        rw [h0, h1, h2, h3] at he <;> cases he
      have ih0 := (certInterval_sound O hL mm env irE scAt vlk hVlk a0 _ h0).2.2.2
      have ih1 := (certInterval_sound O hL mm env irE scAt vlk hVlk a1 _ h1).2.2.2
      have ih2 := (certInterval_sound O hL mm env irE scAt vlk hVlk a2 _ h2).2.2.2
      have ih3 := (certInterval_sound O hL mm env irE scAt vlk hVlk a3 _ h3).2.2.2
      refine ⟨fun _ => hL.isNonNeg_dot4_self _ _ _ _, ?_, fun h => False.elim (Bool.false_ne_true h), fun h => False.elim (Bool.false_ne_true h)⟩
      intro hge
      by_cases hc :
          (vlkAbsGe1e3 (certInterval vlk a0) || vlkAbsGe1e3 (certInterval vlk a1) ||
           vlkAbsGe1e3 (certInterval vlk a2) || vlkAbsGe1e3 (certInterval vlk a3)) = true
      · simp only [Bool.or_eq_true] at hc
        apply hL.isGe1e6_dot4_self
        rcases hc with ((c0 | c1) | c2) | c3
        · exact Or.inl (ih0 c0)
        · exact Or.inr (Or.inl (ih1 c1))
        · exact Or.inr (Or.inr (Or.inl (ih2 c2)))
        · exact Or.inr (Or.inr (Or.inr (ih3 c3)))
      · simp [hc] at hge
    · simp only [h, Bool.false_eq_true, ↓reduceIte]
      exact ⟨fun h => by simp [vlkLb] at h, fun h => by simp [vlkLb] at h,
             fun h => by simp [vlkUbLe1] at h, fun h => by simp [vlkAbsGe1e3] at h⟩
  | .constFloat _ _, _, _ => by simp [certInterval, vlkLb, vlkUbLe1, vlkAbsGe1e3]
  | .rawStreamLoad .., _, _ => by simp [certInterval, vlkLb, vlkUbLe1, vlkAbsGe1e3]
  | .scratchLoad .., _, _ => by simp [certInterval, vlkLb, vlkUbLe1, vlkAbsGe1e3]
  | .sample .., _, _ => by simp [certInterval, vlkLb, vlkUbLe1, vlkAbsGe1e3]

theorem certLowerKind_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk)
    (s : SymS) (x : F32Bits)
    (he : evalSymS O mm env irE scAt s = .vF32 x) :
    (certLowerKind vlk s ≥ 1 → O.isNonNeg x = true) ∧
    (certLowerKind vlk s = 2 → O.isGe1e6 x = true) :=
  let h := certInterval_sound O hL mm env irE scAt vlk hVlk s x he
  ⟨h.1, h.2.1⟩

theorem certLeOne_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk)
    (s : SymS) (x : F32Bits) (hc : certLeOne vlk s = true)
    (he : evalSymS O mm env irE scAt s = .vF32 x) :
    O.isLeOne x = true :=
  (certInterval_sound O hL mm env irE scAt vlk hVlk s x he).2.2.1 hc

theorem certNonNeg_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk)
    (s : SymS) (x : F32Bits) (hc : certNonNeg vlk s = true)
    (he : evalSymS O mm env irE scAt s = .vF32 x) :
    O.isNonNeg x = true :=
  (certLowerKind_sound O hL mm env irE scAt vlk hVlk s x he).1 (by unfold certNonNeg at hc; exact of_decide_eq_true hc)

theorem certLowerBoundGe1e6_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk)
    (s : SymS) (x : F32Bits) (hc : certLowerBoundGe1e6 vlk s = true)
    (he : evalSymS O mm env irE scAt s = .vF32 x) :
    O.isGe1e6 x = true :=
  (certLowerKind_sound O hL mm env irE scAt vlk hVlk s x he).2 (beq_iff_eq.mp hc)

/-- Fast-math `1.0 / b` folds to `.un .rcpStrict b` iff `mm == .fastMath`,
    `fm = true`, and `certLowerBoundGe1e6 vlk b = true`. -/
def mkFdiv (mm : MathMode) (vlk : Nat → Nat → Nat) (fm : Bool) (a b : SymS) : SymS :=
  if mm == .fastMath && fm && a = sF32 bitsOneF32 && certLowerBoundGe1e6 vlk b then
    .un .rcpStrict b
  else
    .bin (.fbin .div fm) a b

theorem evalSymS_mkFdiv (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk)
    (fm : Bool) (a b : SymS) :
    evalSymS O mm env irE scAt (mkFdiv mm vlk fm a b) =
      evalSymS O mm env irE scAt (.bin (.fbin .div fm) a b) := by
  unfold mkFdiv
  by_cases h : (mm == .fastMath && fm && a = sF32 bitsOneF32 && certLowerBoundGe1e6 vlk b) = true
  · simp only [h, ↓reduceIte]
    simp only [Bool.and_eq_true, decide_eq_true_eq] at h
    rcases h with ⟨⟨⟨_, rfl⟩, rfl⟩, hge⟩
    simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary]
    cases hb : evalSymS O mm env irE scAt b with
    | vF32 xv =>
      simp [hL.fast_rcp_ge1e6 xv (certLowerBoundGe1e6_sound O hL mm env irE scAt vlk hVlk b xv hge hb)]
    | _ => rfl
  · simp only [h, Bool.false_eq_true, ↓reduceIte]

/-- Recognizes `select(x > 0.0, x, 1.0)` emitted as the safe domain input to guarded
    `air.fast_rsqrt` / `air.fast_log2`, preventing premature `rsqStrict`/`log2Strict` folding. -/
def isGuardedPosSelect : SymS → Bool
  | .tri .select (.bin (.fcmp .ogt) _ (.leaf (.f32 z))) _ (.leaf (.f32 o)) =>
    z == bitsZeroF32 && o == bitsOneF32
  | _ => false

/-- Smart constructor for `air.fast_rsqrt` aware of `vlk` lower-bound proof. -/
def mkRsqVlk (mm : MathMode) (vlk : Nat → Nat → Nat) (a : SymS) : SymS :=
  match a with
  | .un .fabs x => .bin .pow x (sF32 bitsNegHalfF32)
  | _ =>
    if mm == .fastMath && !isGuardedPosSelect a && certLowerBoundGe1e6 vlk a then
      .un .rsqStrict a
    else
      .un .frsq a

theorem evalSymS_mkRsqVlk (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (a : SymS) :
    evalSymS O mm env irE scAt (mkRsqVlk mm vlk a) =
      evalSymS O mm env irE scAt (.un .frsq a) := by
  have hFallback : ∀ (s : SymS),
      evalSymS O mm env irE scAt
        (if mm == .fastMath && !isGuardedPosSelect s && certLowerBoundGe1e6 vlk s then
          .un .rsqStrict s
        else
          .un .frsq s) =
      evalSymS O mm env irE scAt (.un .frsq s) := by
    intro s
    split
    · rename_i h
      simp only [Bool.and_eq_true] at h
      simp only [evalSymS]
      cases ha : evalSymS O mm env irE scAt s with
      | vF32 xv =>
        exact congrArg SVal.vF32 (hL.fast_rsq_ge1e6 xv
          (certLowerBoundGe1e6_sound O hL mm env irE scAt vlk hVlk s xv h.2 ha)).symm
      | _ => rfl
    · rfl
  unfold mkRsqVlk
  cases a with
  | un uop x =>
    cases uop with
    | fabs =>
      simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary]
      cases evalSymS O mm env irE scAt x with
      | vF32 v =>
        have hp := hL.pow_neg_half (mm == .fastMath) v
        cases h0 : O.fcmp .oeq bitsNegHalfF32 bitsZeroF32 <;>
          simp [ExtOracle.powD3d9, h0] at hp ⊢ <;> exact hp
      | _ =>
        have hNH := hL.pow_nonzero_const bitsNegHalfF32 (by decide) (by decide) (by decide)
        simp [hNH]
    | _ => exact hFallback _
  | _ => exact hFallback _

/-- Smart constructor for `air.fast_fmin` folding `fmin(air.fast_rsqrt(s), FLT_MAX)`
    (including `pow(x, -0.5)` produced by `mkRsqVlk` on `fabs x`) to `.un .rsqStrict s`
    when `s` is statically proven non-negative (`>= 0.0f`). -/
def mkFminVlk (mm : MathMode) (vlk : Nat → Nat → Nat) (a b : SymS) : SymS :=
  match a, b with
  | .un .frsq s, .leaf (.f32 m) =>
    if mm == .fastMath && m == bitsFltMaxF32 && !isGuardedPosSelect s && certNonNeg vlk s then
      .un .rsqStrict s
    else
      .bin .fmin a b
  | .bin .pow x (.leaf (.f32 e)), .leaf (.f32 m) =>
    if mm == .fastMath && e == bitsNegHalfF32 && m == bitsFltMaxF32 then
      .un .rsqStrict (.un .fabs x)
    else
      .bin .fmin a b
  | _, _ => .bin .fmin a b

theorem evalSymS_mkFminVlk (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (a b : SymS) :
    evalSymS O mm env irE scAt (mkFminVlk mm vlk a b) =
      evalSymS O mm env irE scAt (.bin .fmin a b) := by
  unfold mkFminVlk
  cases a with
  | un uop s =>
    cases uop with
    | frsq =>
      cases b with
      | leaf l =>
        cases l with
        | f32 m =>
          dsimp only
          split
          · rename_i h
            simp only [Bool.and_eq_true, beq_iff_eq] at h
            rcases h with ⟨⟨⟨_, hm⟩, _⟩, hnn⟩
            subst hm
            simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary]
            cases hs : evalSymS O mm env irE scAt s with
            | vF32 xv =>
              exact congrArg SVal.vF32 (hL.fast_rsq_nonNeg_fmin xv
                (certNonNeg_sound O hL mm env irE scAt vlk hVlk s xv hnn hs)).symm
            | _ => rfl
          · rfl
        | _ => rfl
      | _ => rfl
    | _ => rfl
  | bin bop x e =>
    cases bop with
    | pow =>
      cases e with
      | leaf le =>
        cases le with
        | f32 ev =>
          cases b with
          | leaf lb =>
            cases lb with
            | f32 m =>
              dsimp only
              split
              · rename_i h
                simp only [Bool.and_eq_true, beq_iff_eq] at h
                rcases h with ⟨⟨_, hev⟩, hm⟩
                subst hev; subst hm
                have hNH := hL.pow_nonzero_const bitsNegHalfF32 (by decide) (by decide) (by decide)
                cases hx : evalSymS O mm env irE scAt x with
                | vF32 xv =>
                  simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary, hx, hNH,
                    Bool.false_eq_true, ↓reduceIte]
                  rw [hL.pow_neg_half (mm == .fastMath) xv]
                  exact congrArg SVal.vF32
                    (hL.fast_rsq_nonNeg_fmin (O.fabs xv) (hL.isNonNeg_abs xv)).symm
                | _ =>
                  simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary, hx, hNH,
                    Bool.false_eq_true, ↓reduceIte]
              · rfl
            | _ => rfl
          | _ => rfl
        | _ => rfl
      | _ => rfl
    | _ => rfl
  | _ => rfl

/-- Smart constructor for `air.fast_log2` aware of `vlk` lower-bound proof. -/
def mkLog2Vlk (mm : MathMode) (vlk : Nat → Nat → Nat) (a : SymS) : SymS :=
  if mm == .fastMath && !isGuardedPosSelect a && certLowerBoundGe1e6 vlk a then
    .un .log2Strict a
  else
    .un .flog2 a

theorem evalSymS_mkLog2Vlk (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (a : SymS) :
    evalSymS O mm env irE scAt (mkLog2Vlk mm vlk a) =
      evalSymS O mm env irE scAt (.un .flog2 a) := by
  unfold mkLog2Vlk
  split
  · rename_i h
    simp only [Bool.and_eq_true] at h
    simp only [evalSymS]
    cases ha : evalSymS O mm env irE scAt a with
    | vF32 xv =>
      exact congrArg SVal.vF32 (hL.fast_log2_ge1e6 xv
        (certLowerBoundGe1e6_sound O hL mm env irE scAt vlk hVlk a xv h.2 ha)).symm
    | _ => rfl
  · rfl

/-- Smart constructor for `air.fast_exp2` handling `log2Strict` folded under `>= 1e-6f`. -/
def mkExp2Vlk (mm : MathMode) (vlk : Nat → Nat → Nat) (a : SymS) : SymS :=
  match a with
  | .bin (.fbin .mul fm) (.leaf (.f32 k)) (.un .log2Strict baseA) =>
    if fm == (mm == .fastMath) && mm == .fastMath && certLowerBoundGe1e6 vlk baseA then
      canonPowNonZero mm baseA k
    else
      mkExp2 mm a
  | _ => mkExp2 mm a

theorem evalSymS_mkExp2Vlk (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (a : SymS) :
    evalSymS O mm env irE scAt (mkExp2Vlk mm vlk a) =
      evalSymS O mm env irE scAt (.un .fexp2 a) := by
  unfold mkExp2Vlk
  cases a with
  | bin op lhs rhs =>
    cases op with
    | fbin fop fm =>
      cases fop <;> try exact evalSymS_mkExp2 O hL mm env irE scAt _
      cases lhs with
      | leaf ll =>
        cases ll with
        | f32 k =>
          cases rhs with
          | un uOp baseA =>
            cases uOp with
            | log2Strict =>
              dsimp only
              by_cases h : (fm == (mm == .fastMath) && mm == .fastMath && certLowerBoundGe1e6 vlk baseA) = true
              · simp only [h, ↓reduceIte]
                simp only [Bool.and_eq_true, beq_iff_eq] at h
                rcases h with ⟨⟨hfm, _⟩, hge⟩
                rw [evalSymS_canonPowNonZero O hL mm env irE scAt baseA k]
                simp only [evalSymS, evalSymLeaf, hfm]
                cases hb : evalSymS O mm env irE scAt baseA with
                | vF32 xv =>
                  simp only [evalSymUnary, evalSymBinary]
                  rw [hL.fast_log2_ge1e6 xv (certLowerBoundGe1e6_sound O hL mm env irE scAt vlk hVlk baseA xv hge hb)]
                | _ => rfl
              · simp only [h, Bool.false_eq_true, ↓reduceIte]
                exact evalSymS_mkExp2 O hL mm env irE scAt _
            | _ => exact evalSymS_mkExp2 O hL mm env irE scAt _
          | _ => exact evalSymS_mkExp2 O hL mm env irE scAt _
        | _ => exact evalSymS_mkExp2 O hL mm env irE scAt _
      | _ => exact evalSymS_mkExp2 O hL mm env irE scAt _
    | _ => exact evalSymS_mkExp2 O hL mm env irE scAt _
  | _ => exact evalSymS_mkExp2 O hL mm env irE scAt _

/-- Smart constructor for `select` handling `Pow(a, b)` with `log2Strict` folded under `>= 1e-6f`
    and guarded `Rcp(x)` with `arcp`-only `fdiv` (`fmf = 16`) under `fastMath`. -/
def mkSelectPowVlk (mm : MathMode) (vlk : Nat → Nat → Nat) (cond t f : SymS) : SymS :=
  match cond, t, f with
  | .bin (.fcmp .oeq) x (.leaf (.f32 z)), .leaf (.f32 tBits),
    .un .fexp2 (.bin (.fbin .mul fm) expR (.un .log2Strict baseA)) =>
    if z = bitsZeroF32 ∧ tBits = bitsOneF32 ∧ fm == (mm == .fastMath) ∧
       mm == .fastMath ∧ expR = x ∧ certLowerBoundGe1e6 vlk baseA then
      .bin .pow baseA x
    else
      mkSelect mm cond t f
  | .bin (.fcmp .oeq) x (.leaf (.f32 z)), .leaf (.f32 tBits),
    .tri .select (.bin (.fcmp .olt) hi (.leaf (.f32 nfm))) (.leaf (.f32 nfm2)) hi2 =>
    if mm == .fastMath ∧ z = bitsZeroF32 ∧ tBits = bitsFltMaxF32 ∧
       nfm = bitsNegFltMaxF32 ∧ nfm2 = bitsNegFltMaxF32 ∧ hi = hi2 then
      match hi with
      | .tri .select (.bin (.fcmp .ogt) raw (.leaf (.f32 fm))) (.leaf (.f32 fm2)) raw2 =>
        if fm = bitsFltMaxF32 ∧ fm2 = bitsFltMaxF32 ∧ raw = raw2 then
          match raw with
          | .bin .fdivArcp (.leaf (.f32 oneB)) denom =>
            if oneB = bitsOneF32 ∧ denom = x then .un .rcpStrict x
            else mkSelect mm cond t f
          | _ => mkSelect mm cond t f
        else mkSelect mm cond t f
      | _ => mkSelect mm cond t f
    else mkSelect mm cond t f
  | _, _, _ => mkSelect mm cond t f

theorem evalSymS_mkSelectPowVlk (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) (cond t f : SymS) :
    evalSymS O mm env irE scAt (mkSelectPowVlk mm vlk cond t f) =
      evalSymS O mm env irE scAt (.tri .select cond t f) := by
  unfold mkSelectPowVlk
  split
  · split
    · rename_i h
      rcases h with ⟨rfl, rfl, hfm, _, rfl, hge⟩
      have hfm' : _ = (mm == .fastMath) := beq_iff_eq.mp hfm
      simp only [evalSymS, evalSymLeaf, hfm']
      cases ha : evalSymS O mm env irE scAt _ with
      | vF32 xv =>
        cases hb : evalSymS O mm env irE scAt _ with
        | vF32 yv =>
          simp only [evalSymUnary, evalSymBinary, evalSymTernary, ExtOracle.powD3d9]
          rw [hL.fast_log2_ge1e6 xv (certLowerBoundGe1e6_sound O hL mm env irE scAt vlk hVlk _ xv hge ha)]
          cases O.fcmp .oeq yv bitsZeroF32 <;> simp
        | _ =>
          simp only [evalSymUnary, evalSymBinary, evalSymTernary]
      | _ =>
        cases hb : evalSymS O mm env irE scAt _ with
        | vF32 yv =>
          simp only [evalSymUnary, evalSymBinary, evalSymTernary]
          cases O.fcmp .oeq yv bitsZeroF32 <;> simp
        | _ =>
          simp only [evalSymUnary, evalSymBinary, evalSymTernary]
    · exact evalSymS_mkSelect O mm env irE scAt _ _ _
  · split
    · rename_i h1
      rcases h1 with ⟨_, rfl, rfl, rfl, rfl, rfl⟩
      split
      · split
        · rename_i h2
          rcases h2 with ⟨rfl, rfl, rfl⟩
          split
          · split
            · rename_i h3
              rcases h3 with ⟨rfl, rfl⟩
              simp only [evalSymS, evalSymLeaf, evalSymUnary, evalSymBinary, evalSymTernary]
              cases evalSymS O mm env irE scAt _ with
              | vF32 xv =>
                have h := (hL.rcpStrict_arcp xv).symm
                simp only [ExtOracle.rcpStrict] at h
                cases h1 : O.fcmp .oeq xv bitsZeroF32 <;>
                cases h2 : O.fcmp .ogt (O.fdivArcp bitsOneF32 xv) bitsFltMaxF32 <;>
                cases h3 : O.fcmp .olt (if O.fcmp .ogt (O.fdivArcp bitsOneF32 xv) bitsFltMaxF32 then bitsFltMaxF32 else O.fdivArcp bitsOneF32 xv) bitsNegFltMaxF32 <;>
                simp_all [ExtOracle.rcpStrict]
              | _ => rfl
            · exact evalSymS_mkSelect O mm env irE scAt _ _ _
          · exact evalSymS_mkSelect O mm env irE scAt _ _ _
        · exact evalSymS_mkSelect O mm env irE scAt _ _ _
      · exact evalSymS_mkSelect O mm env irE scAt _ _ _
    · exact evalSymS_mkSelect O mm env irE scAt _ _ _
  · exact evalSymS_mkSelect O mm env irE scAt _ _ _

end Dxmt9AirValidator
