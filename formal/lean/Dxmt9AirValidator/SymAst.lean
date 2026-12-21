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
  | rcpStrict | sgn | fpTrunc | fpExt | fpToSi | siToFp | uiToFp
  | bitcastToI32 | bitcastToF32 | bNot
  deriving DecidableEq, Repr, BEq, Inhabited

inductive SymBinaryOp where
  | fbin (op : FloatBinOp) (fm : Bool)
  | fmin | fmax | pow | slt | sge
  | fcmp (pred : FcmpPred)
  | ibin (op : IntBinOp)
  | icmp (pred : IcmpPred)
  | bAnd | bOr | bXor
  deriving DecidableEq, Repr, BEq, Inhabited

inductive SymTernaryOp where
  | fma | lrp | cmp | cnd | select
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
  | .un .fpTrunc _ => some .float16
  | .un .bitcastToF32 _ => some .float32
  | .un _ _ => some .float32
  | .bin (.fcmp _) _ _ | .bin (.icmp _) _ _ | .bin .bAnd _ _ | .bin .bOr _ _
  | .bin .bXor _ _ => some .bool
  | .bin (.ibin _) _ _ => some .int32
  | .bin _ _ _ => some .float32
  | .tri .select _ t f =>
    match t.inferScalar with
    | some k => some k
    | none => f.inferScalar
  | .tri _ _ _ _ => some .float32
  | .dot2 .. | .dot3 .. | .dot4 .. | .constFloat .. | .scratchLoad .. | .sample .. => some .float32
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
  | .fddx, .vF32 x => .vF32 (O.fddx x)
  | .fddy, .vF32 x => .vF32 (O.fddy x)
  | .rcpStrict, .vF32 x => .vF32 (O.rcpStrict x)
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
  | .fmin, .vF32 x, .vF32 y => .vF32 (O.fmin x y)
  | .fmax, .vF32 x, .vF32 y => .vF32 (O.fmax x y)
  | .pow, x, .vF32 y =>
    if O.fcmp .oeq y bitsZeroF32 then .vF32 bitsOneF32
    else match x with
      | .vF32 xv => .vF32 (O.powD3d9 (mm == .fastMath) xv y)
      | _ => .vUndef
  | .slt, .vF32 x, .vF32 y => .vF32 (O.sltD3d9 x y)
  | .sge, .vF32 x, .vF32 y => .vF32 (O.sgeD3d9 x y)
  | .fcmp p, .vF32 x, .vF32 y => .vBool (O.fcmp p x y)
  | .ibin op, .vI32 x, .vI32 y => .vI32 (evalIntBinOp op x y)
  | .icmp p, .vI32 x, .vI32 y => .vBool (evalIcmp p x y)
  | .bAnd, .vBool x, .vBool y => .vBool (x && y)
  | .bOr, .vBool x, .vBool y => .vBool (x || y)
  | .bXor, .vBool x, .vBool y => .vBool (xor x y)
  | _, _, _ => .vUndef

def evalSymTernary (O : ExtOracle) (mm : MathMode) : SymTernaryOp → SVal → SVal → SVal → SVal
  | .fma, .vF32 x, .vF32 y, .vF32 z => .vF32 (O.fma x y z)
  | .lrp, .vF32 x, .vF32 y, .vF32 z => .vF32 (O.lrpD3d9 (mm == .fastMath) x y z)
  | .cmp, .vF32 x, y, z => if O.fcmp .oge x bitsZeroF32 then y else z
  | .cnd, .vF32 x, y, z => if O.fcmp .ogt x bitsHalfF32 then y else z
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
    | _, _, _, _ => .vUndef
  | .dot3 a0 a1 a2 b0 b1 b2 =>
    match evalSymS O mm env irE scAt a0, evalSymS O mm env irE scAt a1,
          evalSymS O mm env irE scAt a2, evalSymS O mm env irE scAt b0,
          evalSymS O mm env irE scAt b1, evalSymS O mm env irE scAt b2 with
    | .vF32 x0, .vF32 x1, .vF32 x2, .vF32 y0, .vF32 y1, .vF32 y2 =>
      .vF32 (O.fdot3 x0 x1 x2 y0 y1 y2)
    | _, _, _, _, _, _ => .vUndef
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3 =>
    match evalSymS O mm env irE scAt a0, evalSymS O mm env irE scAt a1,
          evalSymS O mm env irE scAt a2, evalSymS O mm env irE scAt a3,
          evalSymS O mm env irE scAt b0, evalSymS O mm env irE scAt b1,
          evalSymS O mm env irE scAt b2, evalSymS O mm env irE scAt b3 with
    | .vF32 x0, .vF32 x1, .vF32 x2, .vF32 x3, .vF32 y0, .vF32 y1, .vF32 y2, .vF32 y3 =>
      .vF32 (O.fdot4 x0 x1 x2 x3 y0 y1 y2 y3)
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
  | _ => .tri .fma a b c

theorem evalSymS_mkFma (O : ExtOracle) (mm : MathMode)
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
  | .bin (.fcmp .oge) a b, .leaf (.f32 o), .leaf (.f32 z) =>
    if o = bitsOneF32 ∧ z = bitsZeroF32 then .bin .sge a b
    else if b = sF32 bitsZeroF32 then .tri .cmp a t f
    else .tri .select cond t f
  | .bin (.fcmp .oge) a (.leaf (.f32 z)), _, _ =>
    if z = bitsZeroF32 then .tri .cmp a t f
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
        · rfl
      · rfl
  · rfl

-- ============================================================================
-- Certified Non-Negative / `>= 1e-6f` Lower-Bound Transfer (`R-VERIF-28.2`)
-- ============================================================================

/-- Cross-block lower-bound hypothesis on IR variable lanes. -/
def vlkSound (O : ExtOracle) (irE : Nat → VecVal) (vlk : Nat → Nat → Nat) : Prop :=
  ∀ id lane,
    (vlk id lane ≥ 1 → match (irE id).getD lane .vUndef with | .vF32 x => O.isNonNeg x = true | _ => True) ∧
    (vlk id lane ≥ 2 → match (irE id).getD lane .vUndef with | .vF32 x => O.isGe1e6 x = true | _ => True)

/-- Returns `2` when `s` is statically proven `>= 1.0e-6f`, `1` when proven
    `>= 0.0f`, and `0` otherwise. Mirrors `provenLowerBoundForLane` for the
    exact fast-math `RCP` guard emitted by `dxmt9_shader_air_ops.cpp:1537`. -/
def certLowerKind (vlk : Nat → Nat → Nat) : SymS → Nat
  | .leaf (.f32 b) => if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0
  | .leaf (.var id lane) => min 2 (vlk id lane)
  | .un .fabs _ | .un .fsat _ | .un .fexp2 _ | .un .fexp _ | .un .ffrc _ => 1
  | .un .fsqrt x => if certLowerKind vlk x ≥ 1 then 1 else 0
  | .un .frsq x | .un .rcpStrict x => if certLowerKind vlk x == 2 then 1 else 0
  | .bin (.fbin .mul _) a b =>
    if a = b then 1
    else if certLowerKind vlk a ≥ 1 && certLowerKind vlk b ≥ 1 then 1
    else 0
  | .bin (.fbin .add _) a b =>
    let la := certLowerKind vlk a
    let lb := certLowerKind vlk b
    if (la == 2 && lb ≥ 1) || (la ≥ 1 && lb == 2) then 2
    else if la ≥ 1 && lb ≥ 1 then 1
    else 0
  | .bin .fmax a b => max (certLowerKind vlk a) (certLowerKind vlk b)
  | .bin .fmin a b => min (certLowerKind vlk a) (certLowerKind vlk b)
  | .bin .pow _ _ => 1
  | .tri .fma a b c =>
    let lc := certLowerKind vlk c
    if lc == 2 then
      if a = b || (certLowerKind vlk a ≥ 1 && certLowerKind vlk b ≥ 1) then 2 else 0
    else if lc ≥ 1 then
      if a = b || (certLowerKind vlk a ≥ 1 && certLowerKind vlk b ≥ 1) then 1 else 0
    else 0
  | .tri .select _ t f | .tri .cmp _ t f | .tri .cnd _ t f =>
    min (certLowerKind vlk t) (certLowerKind vlk f)
  | .dot2 a0 a1 b0 b1 => if a0 = b0 && a1 = b1 then 1 else 0
  | .dot3 a0 a1 a2 b0 b1 b2 => if a0 = b0 && a1 = b1 && a2 = b2 then 1 else 0
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3 =>
    if a0 = b0 && a1 = b1 && a2 = b2 && a3 = b3 then 1 else 0
  | _ => 0

def certNonNeg (vlk : Nat → Nat → Nat) (s : SymS) : Bool := certLowerKind vlk s ≥ 1
def certLowerBoundGe1e6 (vlk : Nat → Nat → Nat) (s : SymS) : Bool := certLowerKind vlk s == 2

theorem certLowerKind_le_two (vlk : Nat → Nat → Nat) : ∀ (s : SymS), certLowerKind vlk s ≤ 2
  | .leaf l => by
    cases l with
    | f32 b =>
      unfold certLowerKind
      by_cases h1 : f32BitsGe1e6 b = true
      · simp [h1]
      · by_cases h2 : f32BitsGe0 b = true <;> simp [h1, h2]
    | var id lane => simp [certLowerKind]; exact Nat.min_le_left _ _
    | _ => simp [certLowerKind]
  | .un op a => by cases op <;> simp [certLowerKind] <;> split <;> omega
  | .bin op a b => by
    cases op with
    | fbin fop _ =>
      cases fop <;> simp [certLowerKind]
      · split <;> (try split) <;> omega
      · split <;> (try split) <;> omega
    | fmin =>
      have := certLowerKind_le_two vlk a; have := certLowerKind_le_two vlk b
      simp only [certLowerKind]; omega
    | fmax =>
      have := certLowerKind_le_two vlk a; have := certLowerKind_le_two vlk b
      simp only [certLowerKind]; omega
    | pow => simp [certLowerKind]
    | _ => simp [certLowerKind]
  | .tri op _ b c => by
    cases op with
    | fma =>
      simp only [certLowerKind]
      split
      · split <;> omega
      · split
        · split <;> omega
        · omega
    | lrp => simp [certLowerKind]
    | cmp => have := certLowerKind_le_two vlk b; have := certLowerKind_le_two vlk c; simp only [certLowerKind]; omega
    | cnd => have := certLowerKind_le_two vlk b; have := certLowerKind_le_two vlk c; simp only [certLowerKind]; omega
    | select => have := certLowerKind_le_two vlk b; have := certLowerKind_le_two vlk c; simp only [certLowerKind]; omega
  | .dot2 .. => by simp only [certLowerKind]; split <;> omega
  | .dot3 .. => by simp only [certLowerKind]; split <;> omega
  | .dot4 .. => by simp only [certLowerKind]; split <;> omega
  | .constFloat .. => by simp [certLowerKind]
  | .rawStreamLoad .. => by simp [certLowerKind]
  | .scratchLoad .. => by simp [certLowerKind]
  | .sample .. => by simp [certLowerKind]

theorem certLowerKind_sound (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk) :
    ∀ (s : SymS) (x : F32Bits),
      evalSymS O mm env irE scAt s = .vF32 x →
      (certLowerKind vlk s ≥ 1 → O.isNonNeg x = true) ∧
      (certLowerKind vlk s = 2 → O.isGe1e6 x = true)
  | .leaf l, x, he => by
    cases l with
    | f32 b =>
      simp only [evalSymS, evalSymLeaf, SVal.vF32.injEq] at he
      subst he
      unfold certLowerKind
      by_cases h2 : f32BitsGe1e6 b = true
      · simp only [h2, ↓reduceIte]
        have hg := hL.isGe1e6_const b h2
        exact ⟨fun _ => hL.isGe1e6_imp_nonNeg b hg, fun _ => hg⟩
      · by_cases h1 : f32BitsGe0 b = true
        · simp only [h2, h1, Bool.false_eq_true, ↓reduceIte]
          exact ⟨fun _ => hL.isNonNeg_const b h1, fun h => by omega⟩
        · simp only [h2, h1, Bool.false_eq_true, ↓reduceIte]
          exact ⟨fun h => by omega, fun h => by omega⟩
    | var id lane =>
      simp only [evalSymS, evalSymLeaf] at he
      have hv := hVlk id lane
      constructor
      · intro h
        have h1 : vlk id lane ≥ 1 := by simp only [certLowerKind] at h; omega
        have := hv.1 h1; rw [he] at this; exact this
      · intro h
        have h2 : vlk id lane ≥ 2 := by simp only [certLowerKind] at h; omega
        have := hv.2 h2; rw [he] at this; exact this
    | _ =>
      exact ⟨fun h => by simp [certLowerKind] at h, fun h => by simp [certLowerKind] at h⟩
  | .un op a, x, he => by
    cases op <;> simp only [certLowerKind] <;>
      try exact ⟨fun h => by omega, fun h => by omega⟩
    · -- fabs
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_abs _, fun h => by omega⟩
    · -- fsqrt
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      have iha := (certLowerKind_sound O hL mm env irE scAt vlk hVlk a _ ha).1
      constructor
      · intro h; split at h
        · rename_i hge; exact hL.isNonNeg_sqrt _ (iha hge)
        · omega
      · intro h; split at h <;> omega
    · -- frsq
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      have iha := (certLowerKind_sound O hL mm env irE scAt vlk hVlk a _ ha).2
      constructor
      · intro h; split at h
        · rename_i hge; exact hL.isNonNeg_rsq _ (iha (beq_iff_eq.mp hge))
        · omega
      · intro h; split at h <;> omega
    · -- fexp2
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_exp2 _, fun h => by omega⟩
    · -- fexp
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_exp _, fun h => by omega⟩
    · -- ffrc
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_frc _, fun h => by omega⟩
    · -- fsat
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_sat _, fun h => by omega⟩
    · -- rcpStrict
      simp only [evalSymS, evalSymUnary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
      have iha := (certLowerKind_sound O hL mm env irE scAt vlk hVlk a _ ha).2
      constructor
      · intro h; split at h
        · rename_i hge; exact hL.isNonNeg_rcpStrict _ (iha (beq_iff_eq.mp hge))
        · omega
      · intro h; split at h <;> omega
  | .bin op a b, x, he => by
    cases op with
    | fbin fop fm =>
      cases fop <;> simp only [certLowerKind] <;>
        try exact ⟨fun h => by omega, fun h => by omega⟩
      · -- add
        simp only [evalSymS, evalSymBinary] at he
        cases ha : evalSymS O mm env irE scAt a <;>
        cases hb : evalSymS O mm env irE scAt b <;>
          rw [ha, hb] at he <;> cases he
        rename_i ba bb
        have iha := certLowerKind_sound O hL mm env irE scAt vlk hVlk a _ ha
        have ihb := certLowerKind_sound O hL mm env irE scAt vlk hVlk b _ hb
        by_cases h2 : ((certLowerKind vlk a == 2 && decide (certLowerKind vlk b ≥ 1)) ||
                       (decide (certLowerKind vlk a ≥ 1) && certLowerKind vlk b == 2)) = true
        · simp only [h2, ↓reduceIte]
          have hge : O.isGe1e6 (O.fbin .add fm ba bb) = true := by
            simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h2
            rcases h2 with ⟨ha2, hb1⟩ | ⟨ha1, hb2⟩
            · exact hL.isGe1e6_add_left fm _ _ (iha.2 ha2) (ihb.1 hb1)
            · exact hL.isGe1e6_add_right fm _ _ (iha.1 ha1) (ihb.2 hb2)
          exact ⟨fun _ => hL.isGe1e6_imp_nonNeg _ hge, fun _ => hge⟩
        · simp only [h2, Bool.false_eq_true, ↓reduceIte]
          by_cases h1 : (decide (certLowerKind vlk a ≥ 1) && decide (certLowerKind vlk b ≥ 1)) = true
          · simp only [h1, ↓reduceIte]
            simp only [Bool.and_eq_true, decide_eq_true_eq] at h1
            exact ⟨fun _ => hL.isNonNeg_add fm _ _ (iha.1 h1.1) (ihb.1 h1.2), fun h => by omega⟩
          · simp only [h1, Bool.false_eq_true, ↓reduceIte]
            exact ⟨fun h => by omega, fun h => by omega⟩
      · -- mul
        simp only [evalSymS, evalSymBinary] at he
        cases ha : evalSymS O mm env irE scAt a <;>
        cases hb : evalSymS O mm env irE scAt b <;>
          rw [ha, hb] at he <;> cases he
        have iha := (certLowerKind_sound O hL mm env irE scAt vlk hVlk a _ ha).1
        have ihb := (certLowerKind_sound O hL mm env irE scAt vlk hVlk b _ hb).1
        by_cases heq : a = b
        · subst heq
          rw [ha] at hb; cases hb
          simp only [↓reduceIte]
          exact ⟨fun _ => hL.isNonNeg_mul_self fm _, fun h => by omega⟩
        · simp only [heq, ↓reduceIte]
          by_cases h1 : (decide (certLowerKind vlk a ≥ 1) && decide (certLowerKind vlk b ≥ 1)) = true
          · simp only [h1, ↓reduceIte]
            simp only [Bool.and_eq_true, decide_eq_true_eq] at h1
            exact ⟨fun _ => hL.isNonNeg_mul fm _ _ (iha h1.1) (ihb h1.2), fun h => by omega⟩
          · simp only [h1, Bool.false_eq_true, ↓reduceIte]
            exact ⟨fun h => by omega, fun h => by omega⟩
    | fmin =>
      simp only [certLowerKind]
      simp only [evalSymS, evalSymBinary] at he
      cases ha : evalSymS O mm env irE scAt a <;>
      cases hb : evalSymS O mm env irE scAt b <;>
        rw [ha, hb] at he <;> cases he
      have iha := certLowerKind_sound O hL mm env irE scAt vlk hVlk a _ ha
      have ihb := certLowerKind_sound O hL mm env irE scAt vlk hVlk b _ hb
      have hleA := certLowerKind_le_two vlk a
      have hleB := certLowerKind_le_two vlk b
      exact ⟨fun h => hL.isNonNeg_min _ _ (iha.1 (by omega)) (ihb.1 (by omega)),
             fun h => hL.isGe1e6_min _ _ (iha.2 (by omega)) (ihb.2 (by omega))⟩
    | fmax =>
      simp only [certLowerKind]
      simp only [evalSymS, evalSymBinary] at he
      cases ha : evalSymS O mm env irE scAt a <;>
      cases hb : evalSymS O mm env irE scAt b <;>
        rw [ha, hb] at he <;> cases he
      have iha := certLowerKind_sound O hL mm env irE scAt vlk hVlk a _ ha
      have ihb := certLowerKind_sound O hL mm env irE scAt vlk hVlk b _ hb
      constructor
      · intro h
        by_cases hle : certLowerKind vlk a ≤ certLowerKind vlk b
        · have : certLowerKind vlk b ≥ 1 := by omega
          exact hL.isNonNeg_max_right _ _ (ihb.1 this)
        · have : certLowerKind vlk a ≥ 1 := by omega
          exact hL.isNonNeg_max_left _ _ (iha.1 this)
      · intro h
        by_cases hle : certLowerKind vlk a ≤ certLowerKind vlk b
        · have : certLowerKind vlk b = 2 := by
            have := Nat.max_eq_right hle; omega
          exact hL.isGe1e6_max_right _ _ (ihb.2 this)
        · have : certLowerKind vlk a = 2 := by
            have := Nat.max_eq_left (Nat.le_of_not_le hle); omega
          exact hL.isGe1e6_max_left _ _ (iha.2 this)
    | pow =>
      simp only [certLowerKind]
      simp only [evalSymS, evalSymBinary] at he
      cases hb : evalSymS O mm env irE scAt b <;> rw [hb] at he <;> try cases he
      rename_i bb
      by_cases hz : O.fcmp .oeq bb bitsZeroF32 = true
      · simp only [hz, ↓reduceIte, SVal.vF32.injEq] at he
        subst he
        exact ⟨fun _ => hL.isNonNeg_const bitsOneF32 (by decide), fun h => by omega⟩
      · simp only [hz] at he
        cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> cases he
        simp only [ExtOracle.powD3d9, hz]
        exact ⟨fun _ => hL.isNonNeg_exp2 _, fun h => by omega⟩
    | _ => simp only [certLowerKind]; exact ⟨fun h => by omega, fun h => by omega⟩
  | .tri op a b c, x, he => by
    cases op with
    | fma =>
      simp only [certLowerKind]
      simp only [evalSymS, evalSymTernary] at he
      cases ha : evalSymS O mm env irE scAt a <;>
      cases hb : evalSymS O mm env irE scAt b <;>
      cases hc : evalSymS O mm env irE scAt c <;>
        rw [ha, hb, hc] at he <;> cases he
      have iha := (certLowerKind_sound O hL mm env irE scAt vlk hVlk a _ ha).1
      have ihb := (certLowerKind_sound O hL mm env irE scAt vlk hVlk b _ hb).1
      have ihc := certLowerKind_sound O hL mm env irE scAt vlk hVlk c _ hc
      by_cases hc2 : certLowerKind vlk c = 2
      · simp only [hc2, beq_self_eq_true, ↓reduceIte]
        by_cases hab : a = b
        · subst hab; rw [ha] at hb; cases hb
          rename_i ba bc
          have hg := hL.isGe1e6_fma_self ba bc (ihc.2 hc2)
          exact ⟨fun _ => hL.isGe1e6_imp_nonNeg _ hg, fun _ => hg⟩
        · by_cases h1 : (decide (certLowerKind vlk a ≥ 1) && decide (certLowerKind vlk b ≥ 1)) = true
          · simp only [hab, h1, decide_false, Bool.false_or, ↓reduceIte]
            simp only [Bool.and_eq_true, decide_eq_true_eq] at h1
            have hg := hL.isGe1e6_fma_ge _ _ _ (iha h1.1) (ihb h1.2) (ihc.2 hc2)
            exact ⟨fun _ => hL.isGe1e6_imp_nonNeg _ hg, fun _ => hg⟩
          · simp only [hab, h1, decide_false, Bool.false_or, Bool.false_eq_true, ↓reduceIte]
            exact ⟨fun h => by omega, fun h => by omega⟩
      · have hne2 : (certLowerKind vlk c == 2) = false := beq_false_of_ne hc2
        simp only [hne2, Bool.false_eq_true, ↓reduceIte]
        by_cases hc1 : certLowerKind vlk c ≥ 1
        · simp only [hc1, ↓reduceIte]
          by_cases hab : a = b
          · subst hab; rw [ha] at hb; cases hb
            simp only [decide_true, Bool.true_or, ↓reduceIte]
            exact ⟨fun _ => hL.isNonNeg_fma_self _ _ (ihc.1 hc1), fun h => by omega⟩
          · by_cases h1 : (decide (certLowerKind vlk a ≥ 1) && decide (certLowerKind vlk b ≥ 1)) = true
            · simp only [hab, h1, decide_false, Bool.false_or, ↓reduceIte]
              simp only [Bool.and_eq_true, decide_eq_true_eq] at h1
              exact ⟨fun _ => hL.isNonNeg_fma_ge _ _ _ (iha h1.1) (ihb h1.2) (ihc.1 hc1),
                     fun h => by omega⟩
            · simp only [hab, h1, decide_false, Bool.false_or, Bool.false_eq_true, ↓reduceIte]
              exact ⟨fun h => by omega, fun h => by omega⟩
        · simp only [hc1, ↓reduceIte]
          exact ⟨fun h => by omega, fun h => by omega⟩
    | lrp => simp only [certLowerKind]; exact ⟨fun h => by omega, fun h => by omega⟩
    | cmp =>
      simp only [certLowerKind]
      have hleB := certLowerKind_le_two vlk b
      have hleC := certLowerKind_le_two vlk c
      simp only [evalSymS, evalSymTernary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> dsimp only at he <;> try cases he
      split at he
      · have ihb := certLowerKind_sound O hL mm env irE scAt vlk hVlk b x he
        exact ⟨fun h => ihb.1 (by omega), fun h => ihb.2 (by omega)⟩
      · have ihc := certLowerKind_sound O hL mm env irE scAt vlk hVlk c x he
        exact ⟨fun h => ihc.1 (by omega), fun h => ihc.2 (by omega)⟩
    | cnd =>
      simp only [certLowerKind]
      have hleB := certLowerKind_le_two vlk b
      have hleC := certLowerKind_le_two vlk c
      simp only [evalSymS, evalSymTernary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> dsimp only at he <;> try cases he
      split at he
      · have ihb := certLowerKind_sound O hL mm env irE scAt vlk hVlk b x he
        exact ⟨fun h => ihb.1 (by omega), fun h => ihb.2 (by omega)⟩
      · have ihc := certLowerKind_sound O hL mm env irE scAt vlk hVlk c x he
        exact ⟨fun h => ihc.1 (by omega), fun h => ihc.2 (by omega)⟩
    | select =>
      simp only [certLowerKind]
      have hleB := certLowerKind_le_two vlk b
      have hleC := certLowerKind_le_two vlk c
      simp only [evalSymS, evalSymTernary] at he
      cases ha : evalSymS O mm env irE scAt a <;> rw [ha] at he <;> try cases he
      rename_i bv
      cases bv
      · have ihc := certLowerKind_sound O hL mm env irE scAt vlk hVlk c x he
        exact ⟨fun h => ihc.1 (by omega), fun h => ihc.2 (by omega)⟩
      · have ihb := certLowerKind_sound O hL mm env irE scAt vlk hVlk b x he
        exact ⟨fun h => ihb.1 (by omega), fun h => ihb.2 (by omega)⟩
  | .dot2 a0 a1 b0 b1, x, he => by
    simp only [certLowerKind]
    by_cases h : (a0 = b0 && a1 = b1) = true
    · simp only [h, ↓reduceIte]
      simp only [Bool.and_eq_true, decide_eq_true_eq] at h
      rcases h with ⟨rfl, rfl⟩
      simp only [evalSymS] at he
      cases h0 : evalSymS O mm env irE scAt a0 <;>
      cases h1 : evalSymS O mm env irE scAt a1 <;>
        rw [h0, h1] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_dot2_self _ _, fun h => by omega⟩
    · simp only [h, Bool.false_eq_true, ↓reduceIte]
      exact ⟨fun h => by omega, fun h => by omega⟩
  | .dot3 a0 a1 a2 b0 b1 b2, x, he => by
    simp only [certLowerKind]
    by_cases h : (a0 = b0 && a1 = b1 && a2 = b2) = true
    · simp only [h, ↓reduceIte]
      simp only [Bool.and_eq_true, decide_eq_true_eq] at h
      rcases h with ⟨⟨rfl, rfl⟩, rfl⟩
      simp only [evalSymS] at he
      cases h0 : evalSymS O mm env irE scAt a0 <;>
      cases h1 : evalSymS O mm env irE scAt a1 <;>
      cases h2 : evalSymS O mm env irE scAt a2 <;>
        rw [h0, h1, h2] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_dot3_self _ _ _, fun h => by omega⟩
    · simp only [h, Bool.false_eq_true, ↓reduceIte]
      exact ⟨fun h => by omega, fun h => by omega⟩
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3, x, he => by
    simp only [certLowerKind]
    by_cases h : (a0 = b0 && a1 = b1 && a2 = b2 && a3 = b3) = true
    · simp only [h, ↓reduceIte]
      simp only [Bool.and_eq_true, decide_eq_true_eq] at h
      rcases h with ⟨⟨⟨rfl, rfl⟩, rfl⟩, rfl⟩
      simp only [evalSymS] at he
      cases h0 : evalSymS O mm env irE scAt a0 <;>
      cases h1 : evalSymS O mm env irE scAt a1 <;>
      cases h2 : evalSymS O mm env irE scAt a2 <;>
      cases h3 : evalSymS O mm env irE scAt a3 <;>
        rw [h0, h1, h2, h3] at he <;> cases he
      exact ⟨fun _ => hL.isNonNeg_dot4_self _ _ _ _, fun h => by omega⟩
    · simp only [h, Bool.false_eq_true, ↓reduceIte]
      exact ⟨fun h => by omega, fun h => by omega⟩
  | .constFloat _ _, _, _ => ⟨fun h => by simp [certLowerKind] at h, fun h => by simp [certLowerKind] at h⟩
  | .rawStreamLoad .., _, _ => ⟨fun h => by simp [certLowerKind] at h, fun h => by simp [certLowerKind] at h⟩
  | .scratchLoad .., _, _ => ⟨fun h => by simp [certLowerKind] at h, fun h => by simp [certLowerKind] at h⟩
  | .sample .., _, _ => ⟨fun h => by simp [certLowerKind] at h, fun h => by simp [certLowerKind] at h⟩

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

end Dxmt9AirValidator
