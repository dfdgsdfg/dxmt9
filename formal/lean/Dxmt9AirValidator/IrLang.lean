import Dxmt9AirValidator.Oracle

/-!
# Certified AIR Validator — `IrLang` Operational Semantics (`F-SHADER-3.1`)

Complete closed ADT mirroring `dxmt9::ir::IrModule` (all 25 `InstPayload`
variants, all 22 unary / 23 binary / 6 ternary kinds, and all 3 terminators)
with an independent fuel-bounded operational semantics `evalIr`.
-/

namespace Dxmt9AirValidator

inductive ScalarType where
  | void
  | bool
  | int32
  | uint32
  | float16
  | float32
  deriving DecidableEq, Repr, BEq, Inhabited

def ScalarType.ofNat? : Nat → Option ScalarType
  | 0 => some .void
  | 1 => some .bool
  | 2 => some .int32
  | 3 => some .uint32
  | 4 => some .float16
  | 5 => some .float32
  | _ => none

def ScalarType.isFloat : ScalarType → Bool
  | .float16 | .float32 => true
  | _ => false

structure ValueType where
  scalar : ScalarType
  lanes : Nat
  deriving DecidableEq, Repr, BEq, Inhabited

def ValueType.isFloat (vt : ValueType) : Bool := vt.scalar.isFloat

inductive UnaryKind where
  | neg | abs | rcp | rsq | sqrt | exp2 | log2 | frc
  | sin | cos | exp | floor | round | saturate | sgn
  | ddx | ddy | castF32ToF16 | castF16ToF32
  | floatToInt | intToFloat | not
  deriving DecidableEq, Repr, BEq, Inhabited

def UnaryKind.ofNat? : Nat → Option UnaryKind
  | 0  => some .neg
  | 1  => some .abs
  | 2  => some .rcp
  | 3  => some .rsq
  | 4  => some .sqrt
  | 5  => some .exp2
  | 6  => some .log2
  | 7  => some .frc
  | 8  => some .sin
  | 9  => some .cos
  | 10 => some .exp
  | 11 => some .floor
  | 12 => some .round
  | 13 => some .saturate
  | 14 => some .sgn
  | 15 => some .ddx
  | 16 => some .ddy
  | 17 => some .castF32ToF16
  | 18 => some .castF16ToF32
  | 19 => some .floatToInt
  | 20 => some .intToFloat
  | 21 => some .not
  | _  => none

inductive BinaryKind where
  | add | sub | mul | div | min | max | pow
  | slt | sge | eq | ne | gt | ge | lt | le
  | dp2 | dp3 | dp4 | crs | and | or | bitAnd | shr
  deriving DecidableEq, Repr, BEq, Inhabited

def BinaryKind.ofNat? : Nat → Option BinaryKind
  | 0  => some .add
  | 1  => some .sub
  | 2  => some .mul
  | 3  => some .div
  | 4  => some .min
  | 5  => some .max
  | 6  => some .pow
  | 7  => some .slt
  | 8  => some .sge
  | 9  => some .eq
  | 10 => some .ne
  | 11 => some .gt
  | 12 => some .ge
  | 13 => some .lt
  | 14 => some .le
  | 15 => some .dp2
  | 16 => some .dp3
  | 17 => some .dp4
  | 18 => some .crs
  | 19 => some .and
  | 20 => some .or
  | 21 => some .bitAnd
  | 22 => some .shr
  | _  => none

inductive TernaryKind where
  | mad | lrp | cmp | cnd | dp2Add | select
  deriving DecidableEq, Repr, BEq, Inhabited

def TernaryKind.ofNat? : Nat → Option TernaryKind
  | 0 => some .mad
  | 1 => some .lrp
  | 2 => some .cmp
  | 3 => some .cnd
  | 4 => some .dp2Add
  | 5 => some .select
  | _ => none

inductive RuntimeUniformSource where
  | vsConsts | psConsts | progVsFixupConsts | ffpVsConsts
  | ffpPsConsts | drawVolatile | fsVolatile | samplerLodBias
  deriving DecidableEq, Repr, BEq, Inhabited

def RuntimeUniformSource.ofNat? : Nat → Option RuntimeUniformSource
  | 0 => some .vsConsts
  | 1 => some .psConsts
  | 2 => some .progVsFixupConsts
  | 3 => some .ffpVsConsts
  | 4 => some .ffpPsConsts
  | 5 => some .drawVolatile
  | 6 => some .fsVolatile
  | 7 => some .samplerLodBias
  | _ => none

inductive RuntimeUniformField where
  | rawFloat4 | ffpVsScalarU32 | ffpPsTextureFactor | ffpPsStageConstant
  | ffpPsBumpEnvMat | ffpPsBumpEnvLum | progVsHalfPixelFixup | progVsClipPlaneMask
  | progVsClipPlanes | progVsPointSize | progVsPointSizeMin | progVsPointSizeMax
  | ffpPsFogColor | ffpPsFogMode | ffpPsFogSource | ffpPsFogStart
  | ffpPsFogEnd | ffpPsFogDensity | drawVolatileVsBoolMask | drawVolatileVertexBaseIndex
  | drawVolatileVertexStreamOffset | drawVolatileVertexStreamStride
  | drawVolatileStreamInstanceDivisor | fsVolatileAlphaTest | fsVolatileAlphaRef
  | fsVolatileSampleMask | fsVolatilePsBoolMask | samplerLodBiasValue
  deriving DecidableEq, Repr, BEq, Inhabited

def RuntimeUniformField.ofNat? : Nat → Option RuntimeUniformField
  | 0  => some .rawFloat4
  | 1  => some .ffpVsScalarU32
  | 2  => some .ffpPsTextureFactor
  | 3  => some .ffpPsStageConstant
  | 4  => some .ffpPsBumpEnvMat
  | 5  => some .ffpPsBumpEnvLum
  | 6  => some .progVsHalfPixelFixup
  | 7  => some .progVsClipPlaneMask
  | 8  => some .progVsClipPlanes
  | 9  => some .progVsPointSize
  | 10 => some .progVsPointSizeMin
  | 11 => some .progVsPointSizeMax
  | 12 => some .ffpPsFogColor
  | 13 => some .ffpPsFogMode
  | 14 => some .ffpPsFogSource
  | 15 => some .ffpPsFogStart
  | 16 => some .ffpPsFogEnd
  | 17 => some .ffpPsFogDensity
  | 18 => some .drawVolatileVsBoolMask
  | 19 => some .drawVolatileVertexBaseIndex
  | 20 => some .drawVolatileVertexStreamOffset
  | 21 => some .drawVolatileVertexStreamStride
  | 22 => some .drawVolatileStreamInstanceDivisor
  | 23 => some .fsVolatileAlphaTest
  | 24 => some .fsVolatileAlphaRef
  | 25 => some .fsVolatileSampleMask
  | 26 => some .fsVolatilePsBoolMask
  | 27 => some .samplerLodBiasValue
  | _  => none

inductive FunctionConstantId where
  | alphaTestEnable -- 1
  | fogEnable       -- 2
  deriving DecidableEq, Repr, BEq, Inhabited

def FunctionConstantId.ofNat? : Nat → Option FunctionConstantId
  | 1 => some .alphaTestEnable
  | 2 => some .fogEnable
  | _ => none

/-- All 25 `dxmt9::ir::InstPayload` variants. -/
inductive IrPayload where
  | constFloat (bits : F32Bits)
  | constFloat4 (b0 b1 b2 b3 : F32Bits)
  | constInt (w : UInt32)
  | constUInt (w : UInt32)
  | constBool (b : Bool)
  | loadInput (inputId : Nat)
  | loadConstFloat (index : Nat) (relAddr : Option Nat)
  | loadConstInt (index : Nat)
  | loadConstBool (index : Nat)
  | loadScratch (scratchId indexVal : Nat)
  | storeScratch (scratchId indexVal valueVal : Nat) (writeMask : Nat)
  | unaryOp (op : UnaryKind) (src : Nat)
  | binaryOp (op : BinaryKind) (lhs rhs : Nat)
  | ternaryOp (op : TernaryKind) (a b c : Nat)
  | swizzle (src : Nat) (l0 l1 l2 l3 outLanes : Nat)
  | extractLane (src : Nat) (lane : Nat)
  | constructVec (e0 e1 e2 e3 count : Nat)
  | writeMaskMerge (base value mask : Nat)
  | sampleTex (samplerId : Nat) (kind : SampleKind) (coord : Nat)
      (biasOrLod ddx ddy : Option Nat) (projected flip2D : Bool)
      (allowPs1StageProjection : Bool := false) (ps1BumpDelta : Option Nat := none)
  | discard (cond : Option Nat)
  | storeOutput (outputId valueVal : Nat)
  | loadRuntimeUniform (source : RuntimeUniformSource) (field : RuntimeUniformField) (index : Nat)
  | loadFunctionConstant (id : FunctionConstantId)
  | loadVertexStream (stream offsetBytes d3dType staticStride inputId : Nat)
  | phi (incoming : List (Nat × Nat))
  deriving DecidableEq, Repr, BEq, Inhabited

structure IrInst where
  result : Nat
  ty : ValueType
  dead : Bool
  payload : IrPayload
  deriving DecidableEq, Repr, BEq, Inhabited

inductive IrTerm where
  | ret
  | br (target : Nat)
  | condBr (cond thenBlock elseBlock : Nat)
  deriving DecidableEq, Repr, BEq, Inhabited

structure IrBlock where
  id : Nat
  insts : List Nat
  term : IrTerm
  deriving DecidableEq, Repr, BEq, Inhabited

structure IrSamplerInfo where
  index : Nat
  texType : TexType
  isDepth : Bool
  isShadow : Bool
  isHalf : Bool
  fusedTileSlot : Option Nat
  deriving DecidableEq, Repr, BEq, Inhabited

structure IrOutputInfo where
  id : Nat
  ty : ValueType
  outFieldIdx : Nat
  semTag : Nat := 0
  semIdx : Nat := 0
  deriving DecidableEq, Repr, BEq, Inhabited

structure IrInputInfo where
  id : Nat
  regIdx : Nat
  ty : ValueType
  kindTag : Nat -- 0=StageIn, 1=VPos, 2=VFace, 3=PointCoord, 4=LocnF4, 5=LocnF32, 6=C0, 7=C1, 8=CTexDef
  d3dType : Option Nat
  deriving DecidableEq, Repr, BEq, Inhabited

structure IrModule where
  isVs : Bool
  major : Nat
  minor : Nat
  inputs : Array IrInputInfo
  outputs : Array IrOutputInfo
  samplers : Array IrSamplerInfo
  scratchCounts : Array Nat
  defFloats : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits)
  blocks : Array IrBlock
  insts : Array IrInst
  extraVsPosField : Option Nat
  extraFsColorField : Option Nat
  outFieldCount : Nat := 0
  maxConstIdx : Nat
  hasRuntimeConstWrites : Bool
  useDirectBanks : Bool
  useCompactInt : Bool
  isRawBufferPull : Bool
  vertexDefaultStride : Nat
  vertexStreamStrides : Array Nat
  deriving DecidableEq, Repr, BEq, Inhabited

/-- Abstract runtime environment supplying inputs, constant buffers, uniforms,
    vertex streams, and function constants. -/
structure RuntimeEnv where
  inputVal : Nat → VecVal
  constFloat : Nat → VecVal
  constInt : Nat → VecVal
  drawVolatile : Nat → VecVal
  fsVolatile : Nat → VecVal
  runtimeUniform : RuntimeUniformSource → Nat → VecVal
  funcConst : FunctionConstantId → UInt32
  vertexStreamByte : Nat → UInt32 → UInt32
  vertexStreamLoad : Nat → UInt32 → Nat → SVal
  vertexId : UInt32
  instanceId : UInt32
  tileColor : Nat → VecVal

def RuntimeUniformField.f4Index (f : RuntimeUniformField) (idx : Nat) : Nat :=
  match f with
  | .progVsClipPlanes => idx
  | .progVsHalfPixelFixup | .progVsClipPlaneMask | .progVsPointSize => 6
  | .progVsPointSizeMin | .progVsPointSizeMax => 7
  | .ffpPsFogStart | .ffpPsFogEnd | .ffpPsFogDensity => 9
  | .ffpPsFogMode | .ffpPsFogSource => 10
  | .ffpPsTextureFactor => 0
  | .ffpPsStageConstant => 1 + idx
  | .ffpVsScalarU32 => idx / 4
  | .ffpPsBumpEnvMat => 11 + idx
  | .ffpPsBumpEnvLum => 19 + idx / 2
  | .ffpPsFogColor => 23
  | .samplerLodBiasValue => idx / 4
  | .drawVolatileVertexBaseIndex | .drawVolatileVertexStreamOffset
  | .drawVolatileVertexStreamStride | .drawVolatileVsBoolMask => 0
  | .drawVolatileStreamInstanceDivisor => 1 + idx / 4
  | .fsVolatileAlphaTest | .fsVolatileAlphaRef
  | .fsVolatileSampleMask | .fsVolatilePsBoolMask => 0
  | .rawFloat4 => idx

def scalarF32 (v : VecVal) (i : Nat) : F32Bits :=
  match v[i]? with
  | some (.vF32 b) => b
  | _ => bitsZeroF32

def scalarF16 (v : VecVal) (i : Nat) : F16Bits :=
  match v[i]? with
  | some (.vF16 b) => b
  | _ => 0

def scalarI32 (v : VecVal) (i : Nat) : UInt32 :=
  match v[i]? with
  | some (.vI32 w) => w
  | _ => 0

def scalarBool (v : VecVal) (i : Nat) : Bool :=
  match v[i]? with
  | some (.vBool b) => b
  | _ => false

def extractBoolFromMask (mask : UInt32) (idx : Nat) : Bool :=
  ((mask >>> (UInt32.ofNat (idx &&& 31))) &&& 1) != 0

def evalFbinS (O : ExtOracle) (op : FloatBinOp) (fm : Bool) (a b : SVal) : SVal :=
  match a, b with
  | .vF32 x, .vF32 y => .vF32 (O.fbin op fm x y)
  | _, _ => .vUndef

def evalFbin16S (O : ExtOracle) (op : FloatBinOp) (fm : Bool) (a b : SVal) : SVal :=
  match a, b with
  | .vF16 x, .vF16 y => .vF16 (O.fbin16 op fm x y)
  | _, _ => .vUndef

def evalFdot2S (O : ExtOracle) (a0 a1 b0 b1 : SVal) : SVal :=
  match a0, a1, b0, b1 with
  | .vF32 x0, .vF32 x1, .vF32 y0, .vF32 y1 => .vF32 (O.fdot2 x0 x1 y0 y1)
  | .vF16 x0, .vF16 x1, .vF16 y0, .vF16 y1 => .vF16 (O.fdot2_16 x0 x1 y0 y1)
  | _, _, _, _ => .vUndef

def evalFdot3S (O : ExtOracle) (a0 a1 a2 b0 b1 b2 : SVal) : SVal :=
  match a0, a1, a2, b0, b1, b2 with
  | .vF32 x0, .vF32 x1, .vF32 x2, .vF32 y0, .vF32 y1, .vF32 y2 =>
    .vF32 (O.fdot3 x0 x1 x2 y0 y1 y2)
  | .vF16 x0, .vF16 x1, .vF16 x2, .vF16 y0, .vF16 y1, .vF16 y2 =>
    .vF16 (O.fdot3_16 x0 x1 x2 y0 y1 y2)
  | _, _, _, _, _, _ => .vUndef

def evalFdot4S (O : ExtOracle) (a0 a1 a2 a3 b0 b1 b2 b3 : SVal) : SVal :=
  match a0, a1, a2, a3, b0, b1, b2, b3 with
  | .vF32 x0, .vF32 x1, .vF32 x2, .vF32 x3, .vF32 y0, .vF32 y1, .vF32 y2, .vF32 y3 =>
    .vF32 (O.fdot4 x0 x1 x2 x3 y0 y1 y2 y3)
  | .vF16 x0, .vF16 x1, .vF16 x2, .vF16 x3, .vF16 y0, .vF16 y1, .vF16 y2, .vF16 y3 =>
    .vF16 (O.fdot4_16 x0 x1 x2 x3 y0 y1 y2 y3)
  | _, _, _, _, _, _, _, _ => .vUndef

def evalIrUnaryLane (O : ExtOracle) (mm : MathMode) (op : UnaryKind)
    (srcTy : ScalarType) (s : SVal) : SVal :=
  match op, s with
  | .neg, .vF32 x => .vF32 (O.fneg x)
  | .neg, .vF16 x => .vF16 (O.fneg16 x)
  | .abs, .vF32 x => .vF32 (O.fabs x)
  | .abs, .vF16 x => .vF16 (O.fabs16 x)
  | .rcp, .vF32 x =>
    if mm == .fastMath && O.isGe1e6 x then .vF32 (O.fbin .div true bitsOneF32 x)
    else .vF32 (O.rcpStrict x)
  | .rsq, .vF32 x =>
    if mm == .fastMath && O.isGe1e6 x then .vF32 (O.frsq x)
    else .vF32 (O.rsqStrict x)
  | .sqrt, .vF32 x => .vF32 (O.fsqrt x)
  | .exp2, .vF32 x => .vF32 (O.fexp2 x)
  | .exp, .vF32 x => .vF32 (O.fexp x)
  | .log2, .vF32 x =>
    if mm == .fastMath && O.isGe1e6 x then .vF32 (O.flog2 x)
    else .vF32 (O.log2Strict x)
  | .frc, .vF32 x => .vF32 (O.ffrc x)
  | .sin, .vF32 x => .vF32 (O.fsin x)
  | .cos, .vF32 x => .vF32 (O.fcos x)
  | .floor, .vF32 x => .vF32 (O.ffloor x)
  | .round, .vF32 x => .vF32 (O.fround x)
  | .saturate, .vF32 x => .vF32 (O.fsat x)
  | .saturate, .vF16 x => .vF16 (O.fsat16 x)
  | .sgn, .vF32 x => .vF32 (O.sgnD3d9 x)
  | .ddx, .vF32 x => .vF32 (O.fddx x)
  | .ddy, .vF32 x => .vF32 (O.fddy x)
  | .castF32ToF16, .vF32 x => .vF16 (O.fpTrunc x)
  | .castF16ToF32, .vF16 x => .vF32 (O.fpExt x)
  | .floatToInt, .vF32 x => .vI32 (O.fpToSi (O.fround x))
  | .intToFloat, .vI32 w =>
    .vF32 (if srcTy == .uint32 then O.uiToFp w else O.siToFp w)
  | .not, .vBool b => .vBool (!b)
  | _, _ => .vUndef

def evalIrBinaryLane (O : ExtOracle) (mm : MathMode) (op : BinaryKind)
    (lhsTy : ScalarType) (a b : SVal) : SVal :=
  let fm := (mm == .fastMath)
  match op, a, b with
  | .add, .vF32 x, .vF32 y => .vF32 (O.fbin .add fm x y)
  | .sub, .vF32 x, .vF32 y => .vF32 (O.fbin .sub fm x y)
  | .mul, .vF32 x, .vF32 y => .vF32 (O.fbin .mul fm x y)
  | .add, .vF16 x, .vF16 y => .vF16 (O.fbin16 .add fm x y)
  | .sub, .vF16 x, .vF16 y => .vF16 (O.fbin16 .sub fm x y)
  | .mul, .vF16 x, .vF16 y => .vF16 (O.fbin16 .mul fm x y)
  | .div, .vF32 x, .vF32 y => .vF32 (O.fbin .div fm x y)
  | .add, .vI32 x, .vI32 y => .vI32 (x + y)
  | .sub, .vI32 x, .vI32 y => .vI32 (x - y)
  | .mul, .vI32 x, .vI32 y => .vI32 (x * y)
  | .min, .vF32 x, .vF32 y => .vF32 (O.fmin x y)
  | .max, .vF32 x, .vF32 y => .vF32 (O.fmax x y)
  | .min, .vF16 x, .vF16 y => .vF16 (O.fmin16 x y)
  | .max, .vF16 x, .vF16 y => .vF16 (O.fmax16 x y)
  | .pow, x, .vF32 y =>
    if O.fcmp .oeq y bitsZeroF32 then .vF32 bitsOneF32
    else match x with
      | .vF32 xv => .vF32 (O.powD3d9 fm xv y)
      | _ => .vUndef
  | .slt, .vF32 x, .vF32 y => .vF32 (O.sltD3d9 x y)
  | .sge, .vF32 x, .vF32 y => .vF32 (O.sgeD3d9 x y)
  | .slt, .vF16 x, .vF16 y => .vF16 (O.slt16D3d9 x y)
  | .sge, .vF16 x, .vF16 y => .vF16 (O.sge16D3d9 x y)
  | .eq, .vF32 x, .vF32 y => .vBool (O.fcmp .oeq x y)
  | .ne, .vF32 x, .vF32 y => .vBool (O.fcmp .une x y)
  | .gt, .vF32 x, .vF32 y => .vBool (O.fcmp .ogt x y)
  | .ge, .vF32 x, .vF32 y => .vBool (O.fcmp .oge x y)
  | .lt, .vF32 x, .vF32 y => .vBool (O.fcmp .olt x y)
  | .le, .vF32 x, .vF32 y => .vBool (O.fcmp .ole x y)
  | .eq, .vF16 x, .vF16 y => .vBool (O.fcmp16 .oeq x y)
  | .ne, .vF16 x, .vF16 y => .vBool (O.fcmp16 .une x y)
  | .gt, .vF16 x, .vF16 y => .vBool (O.fcmp16 .ogt x y)
  | .ge, .vF16 x, .vF16 y => .vBool (O.fcmp16 .oge x y)
  | .lt, .vF16 x, .vF16 y => .vBool (O.fcmp16 .olt x y)
  | .le, .vF16 x, .vF16 y => .vBool (O.fcmp16 .ole x y)
  | .eq, .vI32 x, .vI32 y => .vBool (evalIcmp .eq x y)
  | .ne, .vI32 x, .vI32 y => .vBool (evalIcmp .ne x y)
  | .gt, .vI32 x, .vI32 y => .vBool (evalIcmp (if lhsTy == .uint32 then .ugt else .sgt) x y)
  | .ge, .vI32 x, .vI32 y => .vBool (evalIcmp (if lhsTy == .uint32 then .uge else .sge) x y)
  | .lt, .vI32 x, .vI32 y => .vBool (evalIcmp (if lhsTy == .uint32 then .ult else .slt) x y)
  | .le, .vI32 x, .vI32 y => .vBool (evalIcmp (if lhsTy == .uint32 then .ule else .sle) x y)
  | .and, .vBool x, .vBool y => .vBool (x && y)
  | .or, .vBool x, .vBool y => .vBool (x || y)
  | .and, .vI32 x, .vI32 y => .vI32 (x &&& y)
  | .or, .vI32 x, .vI32 y => .vI32 (x ||| y)
  | .bitAnd, .vI32 x, .vI32 y => .vI32 (x &&& y)
  | .shr, .vI32 x, .vI32 y => .vI32 (x >>> (y &&& 31))
  | _, _, _ => .vUndef

def evalIrTernaryLane (O : ExtOracle) (mm : MathMode) (op : TernaryKind) (a b c : SVal) : SVal :=
  match op, a, b, c with
  | .mad, .vF32 x, .vF32 y, .vF32 z => .vF32 (O.fma x y z)
  | .mad, .vF16 x, .vF16 y, .vF16 z => .vF16 (O.fma16 x y z)
  | .lrp, .vF32 x, .vF32 y, .vF32 z => .vF32 (O.lrpD3d9 (mm == .fastMath) x y z)
  | .lrp, .vF16 x, .vF16 y, .vF16 z => .vF16 (O.lrp16D3d9 (mm == .fastMath) x y z)
  | .cmp, .vF32 x, y, z => if O.fcmp .oge x bitsZeroF32 then y else z
  | .cmp, .vF16 x, y, z => if O.fcmp16 .oge x bitsZeroF16 then y else z
  | .cnd, .vF32 x, y, z => if O.fcmp .ogt x bitsHalfF32 then y else z
  | .cnd, .vF16 x, y, z => if O.fcmp16 .ogt x bitsHalfF16 then y else z
  | .select, .vBool cond, y, z => if cond then y else z
  | _, _, _, _ => .vUndef

def zipWith3 {α β γ δ : Type} (f : α → β → γ → δ) :
    List α → List β → List γ → List δ
  | a :: as, b :: bs, c :: cs => f a b c :: zipWith3 f as bs cs
  | _, _, _ => []

def lookupDefFloat (defs : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits))
    (idx : Nat) : Option VecVal :=
  match defs.find? (fun e => e.1 == idx) with
  | some (_, x, y, z, w) => some [.vF32 x, .vF32 y, .vF32 z, .vF32 w]
  | none => none

/-- Concrete execution state for `evalIr`. -/
structure IrExecState where
  vals : Nat → VecVal
  scratches : Nat → Nat → VecVal
  outputs : List (Nat × VecVal)
  discarded : Bool

def setVal (f : Nat → VecVal) (k : Nat) (v : VecVal) : Nat → VecVal :=
  fun i => if i == k then v else f i

def setScratch (s : Nat → Nat → VecVal) (sid idx : Nat) (v : VecVal) : Nat → Nat → VecVal :=
  fun s' i' => if s' == sid && i' == idx then v else s s' i'

def writeMaskMergeVec (base val : VecVal) (mask : Nat) : VecVal :=
  (List.range 4).map fun c =>
    if (mask &&& (1 <<< c)) != 0 then val.getD c .vUndef else base.getD c .vUndef

def toF32 (O : ExtOracle) : SVal → SVal
  | .vF16 x => .vF32 (O.fpExt x)
  | _ => .vUndef

def toF16 (O : ExtOracle) : SVal → SVal
  | .vF32 x => .vF16 (O.fpTrunc x)
  | _ => .vUndef

def vecToF32 (O : ExtOracle) (isFloat : Bool) (v : VecVal) : VecVal :=
  if isFloat then v.map (toF32 O) else v

def extractU32FromVec (v : VecVal) (lane : Nat) : UInt32 :=
  match svalBitcastToI32 (v.getD lane .vUndef) with
  | .vI32 w => w
  | _ => 0

structure IrModuleCfg where
  isVs : Bool
  inputs : Array IrInputInfo
  outputs : Array IrOutputInfo
  samplers : Array IrSamplerInfo
  scratchCounts : Array Nat
  defFloats : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits)
  maxConstIdx : Nat
  hasRuntimeConstWrites : Bool
  useCompactInt : Bool
  useDirectBanks : Bool := false
  isRawBufferPull : Bool
  vertexDefaultStride : Nat
  vertexStreamStrides : Array Nat
  deriving DecidableEq, Repr, BEq, Inhabited

def IrModule.toCfg (m : IrModule) : IrModuleCfg :=
  { isVs := m.isVs
    inputs := m.inputs
    outputs := m.outputs
    samplers := m.samplers
    scratchCounts := m.scratchCounts
    defFloats := m.defFloats
    maxConstIdx := m.maxConstIdx
    hasRuntimeConstWrites := m.hasRuntimeConstWrites
    useCompactInt := m.useCompactInt
    useDirectBanks := m.useDirectBanks
    isRawBufferPull := m.isRawBufferPull
    vertexDefaultStride := m.vertexDefaultStride
    vertexStreamStrides := m.vertexStreamStrides }

def evalRawStreamBase (cfg : IrModuleCfg) (env : RuntimeEnv) (stream : Nat) : UInt32 :=
  let dv0 := env.runtimeUniform .drawVolatile 0
  let vBaseIdx := extractU32FromVec dv0 0
  let vStreamOff := extractU32FromVec dv0 1
  let vStreamStride := extractU32FromVec dv0 2
  let stride0 := if vStreamStride != 0 then vStreamStride else UInt32.ofNat cfg.vertexDefaultStride
  let vIdxSum := env.vertexId + vBaseIdx
  let vertexIndex := if evalIcmp .slt vIdxSum 0 then 0 else vIdxSum
  if stream == 0 then
    vStreamOff + vertexIndex * stride0
  else
    let dv := env.runtimeUniform .drawVolatile (1 + (stream >>> 2))
    let divS := extractU32FromVec dv (stream &&& 3)
    let hasDiv := divS != 0
    let safeDiv := if hasDiv then divS else 1
    let instElem := if safeDiv == 0 then 0 else env.instanceId / safeDiv
    let elemS := if hasDiv then instElem else vertexIndex
    elemS * UInt32.ofNat (cfg.vertexStreamStrides.getD stream 0)

def evalVertexStreamDecode (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg) (env : RuntimeEnv)
    (stream offsetBytes d3dType : Nat) : VecVal :=
  let fm := (mm == .fastMath)
  let elemBase := evalRawStreamBase cfg env stream + UInt32.ofNat offsetBytes
  let loadAt := fun (delta : UInt32) (tag : Nat) => env.vertexStreamLoad stream (elemBase + delta) tag
  let loadF32 := fun (delta : UInt32) => loadAt delta 0
  let loadI32 := fun (delta : UInt32) => loadAt delta 1
  let loadU8F := fun (delta : UInt32) =>
    match loadAt delta 3 with | .vI32 w => .vF32 (O.uiToFp w) | _ => .vUndef
  let loadI16F := fun (delta : UInt32) =>
    match loadAt delta 4 with | .vI32 w => .vF32 (O.siToFp w) | _ => .vUndef
  let loadU16F := fun (delta : UInt32) =>
    match loadAt delta 4 with | .vI32 w => .vF32 (O.uiToFp w) | _ => .vUndef
  let loadF16F := fun (delta : UInt32) =>
    match loadAt delta 2 with | .vF16 h => .vF32 (O.fpExt h) | _ => .vUndef
  let mulF := fun (s : SVal) (k : F32Bits) =>
    match s with | .vF32 x => .vF32 (O.fbin .mul fm x k) | _ => .vUndef
  let clampSnorm := fun (s : SVal) =>
    match s with | .vF32 x => .vF32 (O.fmax (O.fmin x bitsOneF32) bitsNegOneF32) | _ => .vUndef
  let decodeSnorm10 := fun (raw : SVal) (shlAmt : UInt32) =>
    match raw with
    | .vI32 w =>
      let sext := evalAshr32 (w <<< shlAmt) 22
      clampSnorm (mulF (.vF32 (O.siToFp sext)) bitsInv511F32)
    | _ => .vUndef
  let z0 : SVal := .vF32 bitsZeroF32
  let o1 : SVal := .vF32 bitsOneF32
  match d3dType with
  | 0 => [loadF32 0, z0, z0, o1]
  | 1 => [loadF32 0, loadF32 4, z0, o1]
  | 2 => [loadF32 0, loadF32 4, loadF32 8, o1]
  | 3 => [loadF32 0, loadF32 4, loadF32 8, loadF32 12]
  | 4 => [mulF (loadU8F 2) bitsInv255F32, mulF (loadU8F 1) bitsInv255F32,
          mulF (loadU8F 0) bitsInv255F32, mulF (loadU8F 3) bitsInv255F32]
  | 5 => [loadU8F 0, loadU8F 1, loadU8F 2, loadU8F 3]
  | 6 => [loadI16F 0, loadI16F 2, z0, o1]
  | 7 => [loadI16F 0, loadI16F 2, loadI16F 4, loadI16F 6]
  | 8 => [mulF (loadU8F 0) bitsInv255F32, mulF (loadU8F 1) bitsInv255F32,
          mulF (loadU8F 2) bitsInv255F32, mulF (loadU8F 3) bitsInv255F32]
  | 9 => [clampSnorm (mulF (loadI16F 0) bitsInv32767F32),
          clampSnorm (mulF (loadI16F 2) bitsInv32767F32), z0, o1]
  | 10 => [clampSnorm (mulF (loadI16F 0) bitsInv32767F32),
           clampSnorm (mulF (loadI16F 2) bitsInv32767F32),
           clampSnorm (mulF (loadI16F 4) bitsInv32767F32),
           clampSnorm (mulF (loadI16F 6) bitsInv32767F32)]
  | 11 => [mulF (loadU16F 0) bitsInv65535F32, mulF (loadU16F 2) bitsInv65535F32, z0, o1]
  | 12 => [mulF (loadU16F 0) bitsInv65535F32, mulF (loadU16F 2) bitsInv65535F32,
           mulF (loadU16F 4) bitsInv65535F32, mulF (loadU16F 6) bitsInv65535F32]
  | 13 =>
    match loadI32 0 with
    | .vI32 w =>
      [.vF32 (O.uiToFp (w &&& 0x3ff)), .vF32 (O.uiToFp ((w >>> 10) &&& 0x3ff)),
       .vF32 (O.uiToFp ((w >>> 20) &&& 0x3ff)), o1]
    | _ => [.vUndef, .vUndef, .vUndef, o1]
  | 14 =>
    let raw := loadI32 0
    [decodeSnorm10 raw 22, decodeSnorm10 raw 12, decodeSnorm10 raw 2, o1]
  | 15 => [loadF16F 0, loadF16F 2, z0, o1]
  | 16 => [loadF16F 0, loadF16F 2, loadF16F 4, loadF16F 6]
  | _ => [z0, z0, z0, z0]

def evalIrLoadInput (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg) (env : RuntimeEnv)
    (iid : Nat) : VecVal :=
  let fm := (mm == .fastMath)
  let z4 : VecVal := [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32]
  let o4 : VecVal := [.vF32 bitsOneF32, .vF32 bitsOneF32, .vF32 bitsOneF32, .vF32 bitsOneF32]
  let n4 : VecVal := [.vF32 bitsNegOneF32, .vF32 bitsNegOneF32, .vF32 bitsNegOneF32, .vF32 bitsNegOneF32]
  let pInit : VecVal := [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsOneF32]
  match cfg.inputs[iid]? with
  | none => z4
  | some info =>
    if cfg.isRawBufferPull then
      if info.regIdx == 0 then
        let q := env.vertexId / 3
        let rem := env.vertexId - q * 3
        let t0 : VecVal := [.vF32 bitsNegOneF32, .vF32 bitsNegOneF32, .vF32 bitsZeroF32, .vF32 bitsOneF32]
        let t1 : VecVal := [.vF32 bitsThreeF32, .vF32 bitsNegOneF32, .vF32 bitsZeroF32, .vF32 bitsOneF32]
        let t2 : VecVal := [.vF32 bitsNegOneF32, .vF32 bitsThreeF32, .vF32 bitsZeroF32, .vF32 bitsOneF32]
        if rem == 0 then t0 else if rem == 1 then t1 else t2
      else z4
    else if !cfg.isVs then
      match info.kindTag with
      | 6 => z4
      | 7 => o4
      | 8 => pInit
      | 1 =>
        let raw := env.inputVal iid
        [evalIrBinaryLane O .strict .sub .float32 (raw.getD 0 .vUndef) (.vF32 bitsHalfF32),
         evalIrBinaryLane O .strict .sub .float32 (raw.getD 1 .vUndef) (.vF32 bitsHalfF32),
         evalIrBinaryLane O .strict .sub .float32 (raw.getD 2 .vUndef) (.vF32 bitsZeroF32),
         evalIrBinaryLane O .strict .sub .float32 (raw.getD 3 .vUndef) (.vF32 bitsZeroF32)]
      | 2 => if scalarBool (env.inputVal iid) 0 then o4 else n4
      | 5 =>
        if info.ty.lanes == 4 then List.replicate 4 ((env.inputVal iid).getD 0 .vUndef)
        else env.inputVal iid
      | _ => env.inputVal iid
    else
      let raw := env.inputVal iid
      match info.d3dType with
      | some 5 => raw.map fun s => match s with | .vI32 w => .vF32 (O.uiToFp w) | _ => .vUndef
      | some 7 => raw.map fun s => match s with | .vI32 w => .vF32 (O.siToFp w) | _ => .vUndef
      | some 13 =>
        match raw.getD 0 .vUndef with
        | .vI32 w =>
          [.vF32 (O.uiToFp (w &&& 0x3ff)), .vF32 (O.uiToFp ((w >>> 10) &&& 0x3ff)),
           .vF32 (O.uiToFp ((w >>> 20) &&& 0x3ff)), .vF32 bitsOneF32]
        | _ => [.vUndef, .vUndef, .vUndef, .vF32 bitsOneF32]
      | some 16 => raw.map fun s => match s with | .vF16 h => .vF32 (O.fpExt h) | _ => .vUndef
      | some 6 =>
        let e0 := match raw.getD 0 .vUndef with | .vI32 w => .vF32 (O.siToFp w) | _ => .vUndef
        let e1 := match raw.getD 1 .vUndef with | .vI32 w => .vF32 (O.siToFp w) | _ => .vUndef
        [e0, e1, .vF32 bitsZeroF32, .vF32 bitsOneF32]
      | some 15 =>
        let e0 := match raw.getD 0 .vUndef with | .vF16 h => .vF32 (O.fpExt h) | _ => .vUndef
        let e1 := match raw.getD 1 .vUndef with | .vF16 h => .vF32 (O.fpExt h) | _ => .vUndef
        [e0, e1, .vF32 bitsZeroF32, .vF32 bitsOneF32]
      | some 14 =>
        let _ := fm
        [raw.getD 0 .vUndef, raw.getD 1 .vUndef, raw.getD 2 .vUndef, .vF32 bitsOneF32]
      | _ => raw

def applyDefFloatOverlays (defs : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits))
    (effIdx : UInt32) (base : VecVal) : VecVal :=
  defs.foldl (fun acc (k, x, y, z, w) =>
    if evalIcmp .eq effIdx (UInt32.ofNat k) then [.vF32 x, .vF32 y, .vF32 z, .vF32 w] else acc) base

def sampleShadowRefSat (O : ExtOracle) : SVal → SVal
  | .vF32 r => .vF32 (O.fsat r)
  | _ => .vUndef

def sampleHalfToF32 (O : ExtOracle) : SVal → SVal
  | .vF16 h => .vF32 (O.fpExt h)
  | _ => .vUndef

def evalIrSampleVal (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg) (env : RuntimeEnv)
    (outScalar : ScalarType) (sid : Nat) (kind : SampleKind)
    (cVal : VecVal) (bVal dxVal dyVal : Option VecVal) (proj flip2D : Bool) : VecVal :=
  match cfg.samplers[sid]? with
  | none => [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32]
  | some sd =>
    match sd.fusedTileSlot with
    | some slot =>
      let tv := env.tileColor slot
      if outScalar == .float16 then tv.map (toF16 O) else tv
    | none =>
      let fm := (mm == .fastMath)
      let needLanes := if sd.texType == .cube || sd.texType == .volume then 3 else 2
      let doProj := (kind == .project || proj) && (sd.isShadow || sd.texType != .cube)
      let baseCoord :=
        if doProj then
          let w := cVal.getD 3 .vUndef
          let raw := if sd.isShadow then [cVal.getD 0 .vUndef, cVal.getD 1 .vUndef, cVal.getD 2 .vUndef]
                     else cVal.take needLanes
          raw.map fun s => evalFbinS O .div fm s w
        else
          if sd.isShadow then cVal.take 2 else cVal.take needLanes
      let shadowRawRef :=
        if doProj then baseCoord.getD 2 (.vF32 bitsZeroF32)
        else if cVal.length ≥ 3 then cVal.getD 2 (.vF32 bitsZeroF32)
        else .vF32 bitsZeroF32
      let coord2 := if sd.isShadow then baseCoord.take 2 else baseCoord
      let coordFinal :=
        if flip2D && (sd.texType == .twoD || sd.texType == .array2D) then
          [coord2.getD 0 .vUndef, evalFbinS O .sub fm (.vF32 bitsOneF32) (coord2.getD 1 .vUndef)] ++ coord2.drop 2
        else coord2
      if kind == .fetch4 && sd.texType == .twoD then
        let wFlt := O.uiToFp (O.texWidth sd.index sd.isDepth)
        let hFlt := O.uiToFp (O.texHeight sd.index sd.isDepth)
        let ofsX := O.fbin .div fm bitsFetch4OfsF32 wFlt
        let ofsY := O.fbin .div fm bitsFetch4OfsF32 hFlt
        let gCoord : VecVal :=
          [evalFbinS O .add fm (coordFinal.getD 0 .vUndef) (.vF32 ofsX),
           evalFbinS O .add fm (coordFinal.getD 1 .vUndef) (.vF32 ofsY)]
        let res := O.sampleTex { samplerIdx := sd.index, kind := .fetch4, texType := sd.texType
                                 isDepth := sd.isDepth, isShadow := false, isHalf := false
                                 coord := gCoord, biasOrLod := none, ddx := none, ddy := none,
                                 shadowRef := none }
        [res.getD 2 .vUndef, res.getD 0 .vUndef, res.getD 1 .vUndef, res.getD 3 .vUndef]
      else if sd.isShadow then
        let ref := sampleShadowRefSat O shadowRawRef
        let isLod := (kind == .lod)
        let isLodOrBias := isLod || (kind == .bias)
        let bS := if isLodOrBias then bVal.map (fun v => v.getD 0 .vUndef) |>.getD (.vF32 bitsZeroF32)
                  else .vF32 bitsZeroF32
        let res := O.sampleTex { samplerIdx := sd.index, kind := if isLod then .lod else .plain
                                 texType := sd.texType, isDepth := true, isShadow := true, isHalf := false
                                 coord := coordFinal, biasOrLod := some bS, ddx := none, ddy := none
                                 shadowRef := some ref }
        List.replicate 4 (res.getD 0 .vUndef)
      else if kind == .grad then
        let ddxV := dxVal.getD []
        let ddyV := dyVal.getD []
        let res := O.sampleTex { samplerIdx := sd.index, kind := .grad, texType := sd.texType
                                 isDepth := sd.isDepth, isShadow := false, isHalf := sd.isHalf
                                 coord := coordFinal, biasOrLod := none
                                 ddx := some (ddxV.take needLanes), ddy := some (ddyV.take needLanes)
                                 shadowRef := none }
        if sd.isDepth then List.replicate 4 (res.getD 0 .vUndef)
        else if sd.isHalf then
          if outScalar == .float16 then res else res.map (sampleHalfToF32 O)
        else res
      else
        let isLod := (kind == .lod)
        let bS := (bVal.map (fun v => v.getD 0 .vUndef)).getD (.vF32 bitsZeroF32)
        let res := O.sampleTex { samplerIdx := sd.index, kind := if isLod then .lod else .plain
                                 texType := sd.texType, isDepth := sd.isDepth, isShadow := false
                                 isHalf := sd.isHalf, coord := coordFinal, biasOrLod := some bS
                                 ddx := none, ddy := none, shadowRef := none }
        if sd.isDepth then List.replicate 4 (res.getD 0 .vUndef)
        else if sd.isHalf then
          if outScalar == .float16 then res else res.map (sampleHalfToF32 O)
        else res

def evalIrInstNonPhi (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (tyOf : Nat → Option ValueType) (env : RuntimeEnv)
    (st : IrExecState) (inst : IrInst) : IrExecState :=
  let getValF32 := fun (id : Nat) =>
    match (tyOf id).map ValueType.scalar with
    | some .float16 => (st.vals id).map (toF32 O)
    | _ => st.vals id
  let getValF16 := fun (id : Nat) =>
    match (tyOf id).map ValueType.scalar with
    | some .float32 => (st.vals id).map (toF16 O)
    | _ => st.vals id
  let wantF16 := (inst.ty.scalar == .float16)
  let rdVal := fun (f16 : Bool) (id : Nat) =>
    if f16 then st.vals id else getValF32 id
  let v : Option VecVal :=
    match inst.payload with
    | .constFloat b =>
      if wantF16 then some [.vF16 (f32BitsToF16Bits b)] else some [.vF32 b]
    | .constFloat4 x y z w =>
      if wantF16 then
        some [.vF16 (f32BitsToF16Bits x), .vF16 (f32BitsToF16Bits y),
              .vF16 (f32BitsToF16Bits z), .vF16 (f32BitsToF16Bits w)]
      else some [.vF32 x, .vF32 y, .vF32 z, .vF32 w]
    | .constInt w => some [.vI32 w]
    | .constUInt w => some [.vI32 w]
    | .constBool b => some [.vBool b]
    | .loadInput iid => some (evalIrLoadInput O mm cfg env iid)
    | .loadConstFloat idx relOpt =>
      match relOpt with
      | none =>
        if !cfg.hasRuntimeConstWrites then
          match lookupDefFloat cfg.defFloats idx with
          | some dv => some dv
          | none =>
            let effIdx := if cfg.useDirectBanks then min idx cfg.maxConstIdx else idx
            some (env.constFloat effIdx)
        else some (env.constFloat idx)
      | some rId =>
        match (st.vals rId).getD 0 .vUndef with
        | .vI32 rw =>
          let effIdx := clampI32Range (UInt32.ofNat idx + rw)
            0 (UInt32.ofNat cfg.maxConstIdx)
          let base := env.constFloat effIdx.toNat
          if !cfg.hasRuntimeConstWrites then
            some (applyDefFloatOverlays cfg.defFloats effIdx base)
          else some base
        | _ => some [.vUndef, .vUndef, .vUndef, .vUndef]
    | .loadConstInt idx =>
      let baseF4 := if cfg.useCompactInt then 0 else (if cfg.isVs then 256 else 224)
      some ((env.constFloat (baseF4 + idx)).map svalBitcastToI32)
    | .loadConstBool idx =>
      let vol := env.runtimeUniform (if cfg.isVs then .drawVolatile else .fsVolatile) 0
      some [.vBool (extractBoolFromMask (extractU32FromVec vol 3) idx)]
    | .loadScratch sid idxId =>
      match (st.vals idxId).getD 0 .vUndef with
      | .vI32 iw =>
        let cnt := cfg.scratchCounts.getD sid 1
        let cIdx := clampI32Range iw 0 (UInt32.ofNat (cnt - 1))
        some (st.scratches sid cIdx.toNat)
      | _ => some [.vUndef, .vUndef, .vUndef, .vUndef]
    | .unaryOp op src =>
      let srcTy := ((tyOf src).map ValueType.scalar).getD .float32
      let sv :=
        if op == .castF16ToF32 then getValF16 src
        else if op == .castF32ToF16 then getValF32 src
        else rdVal wantF16 src
      some (sv.map (evalIrUnaryLane O mm op srcTy))
    | .binaryOp op lhs rhs =>
      match op with
      | .dp2 =>
        let a := rdVal wantF16 lhs; let b := rdVal wantF16 rhs
        some [evalFdot2S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (b.getD 0 .vUndef) (b.getD 1 .vUndef)]
      | .dp3 =>
        let a := rdVal wantF16 lhs; let b := rdVal wantF16 rhs
        some [evalFdot3S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (a.getD 2 .vUndef)
                           (b.getD 0 .vUndef) (b.getD 1 .vUndef) (b.getD 2 .vUndef)]
      | .dp4 =>
        let a := rdVal wantF16 lhs; let b := rdVal wantF16 rhs
        some [evalFdot4S O (a.getD 0 .vUndef) (a.getD 1 .vUndef) (a.getD 2 .vUndef) (a.getD 3 .vUndef)
                           (b.getD 0 .vUndef) (b.getD 1 .vUndef) (b.getD 2 .vUndef) (b.getD 3 .vUndef)]
      | .crs =>
        let fm := (mm == .fastMath)
        let a := rdVal wantF16 lhs; let b := rdVal wantF16 rhs
        let fb := if wantF16 then evalFbin16S O else evalFbinS O
        let mkC := fun i j =>
          fb .sub fm
            (fb .mul fm (a.getD i .vUndef) (b.getD j .vUndef))
            (fb .mul fm (a.getD j .vUndef) (b.getD i .vUndef))
        some [mkC 1 2, mkC 2 0, mkC 0 1, if wantF16 then .vF16 bitsZeroF16 else .vF32 bitsZeroF32]
      | _ =>
        let lhsTy := ((tyOf lhs).map ValueType.scalar).getD .float32
        let rhsTy := ((tyOf rhs).map ValueType.scalar).getD .float32
        let isCmp := op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le
        let cmpF16 := isCmp && lhsTy == .float16 && rhsTy == .float16
        let useF16 := wantF16 || cmpF16
        let av := rdVal useF16 lhs; let bv := rdVal useF16 rhs
        some (List.zipWith (evalIrBinaryLane O mm op lhsTy) av bv)
    | .ternaryOp op aId bId cId =>
      match op with
      | .dp2Add =>
        let fm := (mm == .fastMath)
        let av := rdVal wantF16 aId; let bv := rdVal wantF16 bId; let cv := rdVal wantF16 cId
        let dp := evalFdot2S O (av.getD 0 .vUndef) (av.getD 1 .vUndef) (bv.getD 0 .vUndef) (bv.getD 1 .vUndef)
        let fb := if wantF16 then evalFbin16S O else evalFbinS O
        some [fb .add fm dp (cv.getD 0 .vUndef)]
      | .select =>
        let cond := st.vals aId; let tv := rdVal wantF16 bId; let fv := rdVal wantF16 cId
        if cond.length == 1 then
          some (match cond.getD 0 .vUndef with
            | .vBool true => tv
            | .vBool false => fv
            | _ => List.replicate tv.length .vUndef)
        else
          some (zipWith3 (evalIrTernaryLane O mm .select) cond tv fv)
      | _ =>
        some (zipWith3 (evalIrTernaryLane O mm op) (rdVal wantF16 aId) (rdVal wantF16 bId) (rdVal wantF16 cId))
    | .swizzle src l0 l1 l2 l3 outLanes =>
      let sv := rdVal wantF16 src
      let lanes := [l0, l1, l2, l3].take outLanes
      if sv.length == 1 then
        some (List.replicate outLanes (sv.getD 0 .vUndef))
      else
        some (lanes.map fun l => sv.getD l .vUndef)
    | .extractLane src lane =>
      some [(rdVal wantF16 src).getD lane .vUndef]
    | .constructVec e0 e1 e2 e3 count =>
      let es := [e0, e1, e2, e3].take count
      some (es.map fun e => (rdVal wantF16 e).getD 0 .vUndef)
    | .writeMaskMerge baseId valId mask =>
      some (writeMaskMergeVec (rdVal wantF16 baseId) (rdVal wantF16 valId) mask)
    | .sampleTex sid kind coordId biasOpt ddxOpt ddyOpt proj flip2D _ _ =>
      some (evalIrSampleVal O mm cfg env inst.ty.scalar sid kind
        (getValF32 coordId) (biasOpt.map getValF32) (ddxOpt.map getValF32) (ddyOpt.map getValF32) proj flip2D)
    | .loadRuntimeUniform src field idx =>
      let f4 := env.runtimeUniform src (field.f4Index idx)
      match field with
      | .rawFloat4 | .ffpPsTextureFactor | .ffpPsStageConstant
      | .ffpPsBumpEnvMat | .progVsClipPlanes | .ffpPsFogColor => some f4
      | .ffpVsScalarU32 => some [svalBitcastToI32 (f4.getD (idx &&& 3) .vUndef)]
      | .samplerLodBiasValue => some [f4.getD (idx &&& 3) .vUndef]
      | .ffpPsBumpEnvLum =>
        let bl := (idx &&& 1) * 2
        some [f4.getD bl .vUndef, f4.getD (bl + 1) .vUndef, .vF32 bitsZeroF32, .vF32 bitsZeroF32]
      | .progVsHalfPixelFixup => some [f4.getD 0 .vUndef, f4.getD 1 .vUndef]
      | .progVsClipPlaneMask | .ffpPsFogMode | .drawVolatileVertexStreamStride
      | .fsVolatileSampleMask => some [svalBitcastToI32 (f4.getD 2 .vUndef)]
      | .ffpPsFogEnd => some [f4.getD 2 .vUndef]
      | .progVsPointSize | .ffpPsFogDensity => some [f4.getD 3 .vUndef]
      | .ffpPsFogSource | .drawVolatileVsBoolMask | .fsVolatilePsBoolMask =>
        some [svalBitcastToI32 (f4.getD 3 .vUndef)]
      | .progVsPointSizeMin => some [f4.getD 0 .vUndef]
      | .drawVolatileVertexBaseIndex | .fsVolatileAlphaTest =>
        some [svalBitcastToI32 (f4.getD 0 .vUndef)]
      | .progVsPointSizeMax | .ffpPsFogStart | .fsVolatileAlphaRef => some [f4.getD 1 .vUndef]
      | .drawVolatileVertexStreamOffset => some [svalBitcastToI32 (f4.getD 1 .vUndef)]
      | .drawVolatileStreamInstanceDivisor => some [svalBitcastToI32 (f4.getD (idx &&& 3) .vUndef)]
    | .loadFunctionConstant fcId => some [.vI32 (env.funcConst fcId)]
    | .loadVertexStream stream offsetBytes d3dType _ _ =>
      some (evalVertexStreamDecode O mm cfg env stream offsetBytes d3dType)
    | .phi _ | .storeScratch _ _ _ _ | .discard _ | .storeOutput _ _ => none
  match inst.payload with
  | .storeScratch sid idxId valId mask =>
    if mask == 0 then st
    else match (st.vals idxId).getD 0 .vUndef with
      | .vI32 iw =>
        let cnt := cfg.scratchCounts.getD sid 1
        let cIdx := clampI32Range iw 0 (UInt32.ofNat (cnt - 1))
        let sv := getValF32 valId
        let merged :=
          if mask == 0xf then sv
          else writeMaskMergeVec (st.scratches sid cIdx.toNat) sv mask
        { st with scratches := setScratch st.scratches sid cIdx.toNat merged }
      | _ => st
  | .discard none => { st with discarded := true }
  | .discard (some condId) =>
    if scalarBool (st.vals condId) 0 then { st with discarded := true } else st
  | .storeOutput outId valId =>
    let fieldIdx := (cfg.outputs[outId]?.map (·.outFieldIdx)).getD outId
    let outScalar := (cfg.outputs[outId]?.map (·.ty.scalar)).getD .float32
    let outV :=
      if outScalar == .float16 then getValF16 valId
      else if outScalar == .float32 then getValF32 valId
      else st.vals valId
    let filtered := st.outputs.filter (fun e => e.1 != fieldIdx)
    { st with outputs := filtered ++ [(fieldIdx, outV)] }
  | _ =>
    match v with
    | some outV => { st with vals := setVal st.vals inst.result outV }
    | none => st

def evalIrInst (O : ExtOracle) (mm : MathMode) (m : IrModule) (env : RuntimeEnv)
    (prevBb : Nat) (st : IrExecState) (instIdx : Nat) : IrExecState :=
  match m.insts[instIdx]? with
  | none => st
  | some inst =>
    if inst.dead then st
    else match inst.payload with
    | .phi incoming =>
      match incoming.find? (fun e => e.1 == prevBb) with
      | some (_, valId) => { st with vals := setVal st.vals inst.result (st.vals valId) }
      | none => st
    | _ => evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st inst

def evalIrBlock (O : ExtOracle) (mm : MathMode) (m : IrModule) (env : RuntimeEnv)
    (prevBb : Nat) (st : IrExecState) (insts : List Nat) : IrExecState :=
  insts.foldl (evalIrInst O mm m env prevBb) st

def initIrState : IrExecState :=
  { vals := fun _ => []
    scratches := fun _ _ => [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32]
    outputs := []
    discarded := false }

def finalizeIrOutputs (m : IrModule) (outs : List (Nat × VecVal)) : List (Nat × VecVal) :=
  let withPos : List (Nat × VecVal) :=
    match m.extraVsPosField with
    | some f => outs.filter (fun (e : Nat × VecVal) => e.1 != f) ++
        [(f, [SVal.vF32 bitsZeroF32, SVal.vF32 bitsZeroF32, SVal.vF32 bitsZeroF32, SVal.vF32 bitsOneF32])]
    | none => outs
  let final : List (Nat × VecVal) :=
    match m.extraFsColorField with
    | some f => withPos.filter (fun (e : Nat × VecVal) => e.1 != f) ++
        [(f, [SVal.vF32 bitsZeroF32, SVal.vF32 bitsZeroF32, SVal.vF32 bitsZeroF32, SVal.vF32 bitsZeroF32])]
    | none => withPos
  (List.range m.outFieldCount).map fun f =>
    (f, ((final.find? (fun (e : Nat × VecVal) => e.1 == f)).map Prod.snd).getD [])

/-- Fuel-bounded operational semantics for `IrModule` (1 fuel per block step). -/
def evalIrFrom (O : ExtOracle) (mm : MathMode) (m : IrModule) (env : RuntimeEnv) :
    Nat → Nat → Nat → IrExecState → EvalResult
  | 0, _, _, _ => .outOfFuel
  | fuel + 1, curBb, prevBb, st =>
    match m.blocks[curBb]? with
    | none => .err "missing ir block"
    | some bb =>
      let st' := evalIrBlock O mm m env prevBb st bb.insts
      match bb.term with
      | .ret =>
        .done { outputs := finalizeIrOutputs m st'.outputs, discarded := st'.discarded }
      | .br tgt =>
        evalIrFrom O mm m env fuel tgt curBb st'
      | .condBr condId tBb eBb =>
        let nextBb := if scalarBool (st'.vals condId) 0 then tBb else eBb
        evalIrFrom O mm m env fuel nextBb curBb st'

def evalIr (O : ExtOracle) (mm : MathMode) (m : IrModule) (env : RuntimeEnv)
    (fuel : Nat) : EvalResult :=
  evalIrFrom O mm m env fuel 0 0 initIrState

/-- Fuel monotonicity: any terminating IR execution produces the same result with more fuel. -/
theorem evalIrFrom_fuel_mono (O : ExtOracle) (mm : MathMode) (m : IrModule) (env : RuntimeEnv) :
    ∀ (fuel fuel' curBb prevBb : Nat) (st : IrExecState) (obs : FinalObs),
      fuel ≤ fuel' →
      evalIrFrom O mm m env fuel curBb prevBb st = .done obs →
      evalIrFrom O mm m env fuel' curBb prevBb st = .done obs := by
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
      unfold evalIrFrom at hrun ⊢
      cases hb : m.blocks[curBb]? with
      | none => simp [hb] at hrun
      | some bb =>
        simp only [hb] at hrun ⊢
        cases ht : bb.term with
        | ret =>
          simp only [ht] at hrun ⊢
          exact hrun
        | br tgt =>
          simp only [ht] at hrun ⊢
          exact ih k' tgt curBb _ obs (by omega) hrun
        | condBr condId tBb eBb =>
          simp only [ht] at hrun ⊢
          exact ih k' _ curBb _ obs (by omega) hrun

theorem evalIr_fuel_mono (O : ExtOracle) (mm : MathMode) (m : IrModule) (env : RuntimeEnv)
    (fuel fuel' : Nat) (obs : FinalObs)
    (hle : fuel ≤ fuel') (hrun : evalIr O mm m env fuel = .done obs) :
    evalIr O mm m env fuel' = .done obs :=
  evalIrFrom_fuel_mono O mm m env fuel fuel' 0 0 initIrState obs hle hrun

/-- Determinism of `evalIr`. -/
theorem evalIr_deterministic (O : ExtOracle) (mm : MathMode) (m : IrModule) (env : RuntimeEnv)
    (fuel : Nat) (obs1 obs2 : FinalObs)
    (h1 : evalIr O mm m env fuel = .done obs1)
    (h2 : evalIr O mm m env fuel = .done obs2) : obs1 = obs2 := by
  rw [h1] at h2
  injection h2

end Dxmt9AirValidator
