import Dxmt9TbdrValidator.GeomAlignValidator

/-!
# End-to-End TBDR Lowering IR & Symbolic GPU Memory Algebra (`Dxmt9TbdrValidator.LoweringLang`)

Defines:
- Subresource-indexed `SymMemVal` and polymorphic `GpuAlgebra α`
- `FullscreenWitness` (raw state + exact-rational geometry witness for `fullOver`)
- `D3d9Op` (source V2 wire stream semantics with subresource masks)
- `Metal4Op` (emitted Metal 4 render/compute/sync trace with 8-slot `logToPhys`,
  subresource masks, and bound PSO `[[color(k)]]` tile-input slots)
- `LoweringTrace` (`LOWERING_TRACE_V1`)
-/

namespace Dxmt9TbdrValidator

inductive SymMemVal where
  | init (texId aspect sub : Nat)
  | undef
  | clear (opId tag : Nat)
  | draw (opId : Nat) (inputs : List (Nat × Nat × Nat × SymMemVal))
  | partialClear (opId tag : Nat) (prev : SymMemVal)
  | surfaceCopy (opId : Nat) (src : SymMemVal) (prevOpt : Option SymMemVal)
  deriving Repr, Inhabited

mutual
private def decEqSymVal : (a b : SymMemVal) → Decidable (a = b)
  | .init t1 a1 s1, .init t2 a2 s2 =>
    match decEq t1 t2, decEq a1 a2, decEq s1 s2 with
    | isTrue rfl, isTrue rfl, isTrue rfl => isTrue rfl
    | isFalse h, _, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, isFalse h, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, _, isFalse h => isFalse (by intro he; cases he; exact h rfl)
  | .undef, .undef => isTrue rfl
  | .clear o1 g1, .clear o2 g2 =>
    match decEq o1 o2, decEq g1 g2 with
    | isTrue rfl, isTrue rfl => isTrue rfl
    | isFalse h, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, isFalse h => isFalse (by intro he; cases he; exact h rfl)
  | .draw o1 i1, .draw o2 i2 =>
    match decEq o1 o2, decEqSymInputs i1 i2 with
    | isTrue rfl, isTrue rfl => isTrue rfl
    | isFalse h, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, isFalse h => isFalse (by intro he; cases he; exact h rfl)
  | .partialClear o1 g1 p1, .partialClear o2 g2 p2 =>
    match decEq o1 o2, decEq g1 g2, decEqSymVal p1 p2 with
    | isTrue rfl, isTrue rfl, isTrue rfl => isTrue rfl
    | isFalse h, _, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, isFalse h, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, _, isFalse h => isFalse (by intro he; cases he; exact h rfl)
  | .surfaceCopy o1 s1 p1, .surfaceCopy o2 s2 p2 =>
    match decEq o1 o2, decEqSymVal s1 s2, decEqSymOpt p1 p2 with
    | isTrue rfl, isTrue rfl, isTrue rfl => isTrue rfl
    | isFalse h, _, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, isFalse h, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, _, isFalse h => isFalse (by intro he; cases he; exact h rfl)
  | .init _ _ _, .undef => isFalse (by intro h; cases h)
  | .init _ _ _, .clear _ _ => isFalse (by intro h; cases h)
  | .init _ _ _, .draw _ _ => isFalse (by intro h; cases h)
  | .init _ _ _, .partialClear _ _ _ => isFalse (by intro h; cases h)
  | .init _ _ _, .surfaceCopy _ _ _ => isFalse (by intro h; cases h)
  | .undef, .init _ _ _ => isFalse (by intro h; cases h)
  | .undef, .clear _ _ => isFalse (by intro h; cases h)
  | .undef, .draw _ _ => isFalse (by intro h; cases h)
  | .undef, .partialClear _ _ _ => isFalse (by intro h; cases h)
  | .undef, .surfaceCopy _ _ _ => isFalse (by intro h; cases h)
  | .clear _ _, .init _ _ _ => isFalse (by intro h; cases h)
  | .clear _ _, .undef => isFalse (by intro h; cases h)
  | .clear _ _, .draw _ _ => isFalse (by intro h; cases h)
  | .clear _ _, .partialClear _ _ _ => isFalse (by intro h; cases h)
  | .clear _ _, .surfaceCopy _ _ _ => isFalse (by intro h; cases h)
  | .draw _ _, .init _ _ _ => isFalse (by intro h; cases h)
  | .draw _ _, .undef => isFalse (by intro h; cases h)
  | .draw _ _, .clear _ _ => isFalse (by intro h; cases h)
  | .draw _ _, .partialClear _ _ _ => isFalse (by intro h; cases h)
  | .draw _ _, .surfaceCopy _ _ _ => isFalse (by intro h; cases h)
  | .partialClear _ _ _, .init _ _ _ => isFalse (by intro h; cases h)
  | .partialClear _ _ _, .undef => isFalse (by intro h; cases h)
  | .partialClear _ _ _, .clear _ _ => isFalse (by intro h; cases h)
  | .partialClear _ _ _, .draw _ _ => isFalse (by intro h; cases h)
  | .partialClear _ _ _, .surfaceCopy _ _ _ => isFalse (by intro h; cases h)
  | .surfaceCopy _ _ _, .init _ _ _ => isFalse (by intro h; cases h)
  | .surfaceCopy _ _ _, .undef => isFalse (by intro h; cases h)
  | .surfaceCopy _ _ _, .clear _ _ => isFalse (by intro h; cases h)
  | .surfaceCopy _ _ _, .draw _ _ => isFalse (by intro h; cases h)
  | .surfaceCopy _ _ _, .partialClear _ _ _ => isFalse (by intro h; cases h)

private def decEqSymInputs :
    (a b : List (Nat × Nat × Nat × SymMemVal)) → Decidable (a = b)
  | [], [] => isTrue rfl
  | (t1, a1, s1, v1) :: r1, (t2, a2, s2, v2) :: r2 =>
    match decEq t1 t2, decEq a1 a2, decEq s1 s2, decEqSymVal v1 v2, decEqSymInputs r1 r2 with
    | isTrue rfl, isTrue rfl, isTrue rfl, isTrue rfl, isTrue rfl => isTrue rfl
    | isFalse h, _, _, _, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, isFalse h, _, _, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, _, isFalse h, _, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, _, _, isFalse h, _ => isFalse (by intro he; cases he; exact h rfl)
    | _, _, _, _, isFalse h => isFalse (by intro he; cases he; exact h rfl)
  | [], _ :: _ => isFalse (by intro h; cases h)
  | _ :: _, [] => isFalse (by intro h; cases h)

private def decEqSymOpt : (a b : Option SymMemVal) → Decidable (a = b)
  | none, none => isTrue rfl
  | some v1, some v2 =>
    match decEqSymVal v1 v2 with
    | isTrue rfl => isTrue rfl
    | isFalse h => isFalse (by intro he; cases he; exact h rfl)
  | none, some _ => isFalse (by intro h; cases h)
  | some _, none => isFalse (by intro h; cases h)
end

instance : DecidableEq SymMemVal := decEqSymVal

inductive ObsVal (α : Type) where
  | present (opId texId : Nat) (val : α)
  | readback (opId texId : Nat) (val : α)
  | query (opId drawCount : Nat)
  deriving Repr, DecidableEq, Inhabited

abbrev SymObs := ObsVal SymMemVal

structure GpuAlgebra (α : Type) where
  mkInit : Nat → Nat → Nat → α
  mkUndef : α
  mkClear : Nat → Nat → α
  mkDraw : Nat → List (Nat × Nat × Nat × α) → α
  mkPartialClear : Nat → Nat → α → α
  mkSurfaceCopy : Nat → α → Option α → α

def symAlgebra : GpuAlgebra SymMemVal where
  mkInit := SymMemVal.init
  mkUndef := SymMemVal.undef
  mkClear := SymMemVal.clear
  mkDraw := SymMemVal.draw
  mkPartialClear := SymMemVal.partialClear
  mkSurfaceCopy := SymMemVal.surfaceCopy

mutual
def evalSymVal {α : Type} (alg : GpuAlgebra α) : SymMemVal → α
  | .init t a s => alg.mkInit t a s
  | .undef => alg.mkUndef
  | .clear op tag => alg.mkClear op tag
  | .draw op inputs => alg.mkDraw op (evalSymInputs alg inputs)
  | .partialClear op tag prev => alg.mkPartialClear op tag (evalSymVal alg prev)
  | .surfaceCopy op src prevOpt =>
    alg.mkSurfaceCopy op (evalSymVal alg src) (prevOpt.map (evalSymVal alg))

def evalSymInputs {α : Type} (alg : GpuAlgebra α) :
    List (Nat × Nat × Nat × SymMemVal) → List (Nat × Nat × Nat × α)
  | [] => []
  | (t, a, s, v) :: rest => (t, a, s, evalSymVal alg v) :: evalSymInputs alg rest
end

def mapObs {α β : Type} (f : α → β) : ObsVal α → ObsVal β
  | .present op t v => .present op t (f v)
  | .readback op t v => .readback op t (f v)
  | .query op c => .query op c

/-- Raw render-state + exact-rational geometry witness proving a draw genuinely
    performs an opaque fullscreen overwrite on every claimed color/depth bit. -/
structure FullscreenWitness where
  alphaTestEnable : Nat := 0
  alphaFunc : Nat := 8
  stencilEnable : Nat := 0
  stencilFunc : Nat := 8
  twoSided : Nat := 0
  stencilCcwFunc : Nat := 8
  clipPlaneEnable : Nat := 0
  fillMode : Nat := 3
  cullMode : Nat := 1
  zEnable : Nat := 0
  zWriteEnable : Nat := 0
  zFunc : Nat := 8
  blendEnable : Nat := 0
  srcBlend : Nat := 2
  dstBlend : Nat := 1
  blendOp : Nat := 1
  sepAlpha : Nat := 0
  srcBlendAlpha : Nat := 2
  dstBlendAlpha : Nat := 1
  blendOpAlpha : Nat := 1
  cwe : List Nat := [0xf, 0xf, 0xf, 0xf]
  psUsesDiscard : Bool := false
  psWrittenMask : Nat := 0
  vsPassThroughOrPosT : Bool := false
  hasDepth : Bool := false
  rtW : Nat := 0
  rtH : Nat := 0
  vpX : Nat := 0
  vpY : Nat := 0
  vpW : Nat := 0
  vpH : Nat := 0
  scEnable : Nat := 0
  scLeft : Int := 0
  scTop : Int := 0
  scRight : Int := 0
  scBottom : Int := 0
  isStrip : Bool := false
  pts : List GeomPt := []
  deriving Repr, DecidableEq, Inhabited

/-- Subresource mask convention: `0` = all subresources; nonzero = 64-bit `(mip, slice)` bitmask. -/
inductive D3d9Op where
  | clear (opId : Nat) (rts : List Nat) (ds aspects : Nat) (fullCov : Bool)
      (cTag zTag sTag : Nat) (rtSubMasks : List Nat := []) (dsSubMask : Nat := 0)
  | draw (opId : Nat) (rts : List Nat) (ds colorWriteMask : Nat)
      (writesDepth writesStencil : Bool)
      (fullOverColorMask : Nat) (fullOverDepth fullOverStencil : Bool)
      (readsDepth readsStencil : Bool)
      (sampled : List (Nat × Nat × Nat)) (hasActiveQuery : Bool)
      (rtSubMasks : List Nat := []) (dsSubMask : Nat := 0)
      (fw : Option FullscreenWitness := none)
  | surfaceOp (opId srcTex srcAsp dstTex dstAsp : Nat) (fullOver : Bool) (valTag : Nat)
      (srcSubMask : Nat := 0) (dstSubMask : Nat := 0)
  | query (opId : Nat)
  | readback (opId srcTex : Nat) (srcSub : Nat := 0) (srcSubMask : Nat := 0)
  | present (opId srcTex autoDs : Nat) (discardBb discardDs : Bool)
      (srcSub : Nat := 0) (srcSubMask : Nat := 0)
  deriving Repr, DecidableEq, Inhabited

/-- Load action ordinals: `0=DontCare`, `1=Load`, `2=Clear`.
    Store action ordinals: `0=DontCare`, `1=Store`, `2=Unknown`, `3=MsaaResolveOnly`. -/
structure M4ColorAttach where
  texId : Nat := 0
  loadAct : Nat := 1
  storeAct : Nat := 1
  clearOpId : Nat := 0
  clearTag : Nat := 0
  isMemoryless : Bool := false
  subMask : Nat := 0
  resolveTexId : Nat := 0
  pixelFormat : Nat := 0
  isSrgb : Bool := false
  deriving Repr, DecidableEq, Inhabited

structure M4DsAttach where
  texId : Nat := 0
  hasDepth : Bool := false
  dLoad : Nat := 1
  dStore : Nat := 1
  dClearOp : Nat := 0
  dClearTag : Nat := 0
  hasStencil : Bool := false
  sLoad : Nat := 1
  sStore : Nat := 1
  sClearOp : Nat := 0
  sClearTag : Nat := 0
  isMemoryless : Bool := false
  subMask : Nat := 0
  deriving Repr, DecidableEq, Inhabited

inductive Metal4Op where
  | barrier (prodMask consMask : Nat) (deviceVis : Bool)
  | fenceUpdate (slot prodMask : Nat)
  | fenceWait (slot consMask : Nat)
  | promoteMemoryless (texId : Nat)
  | openPass (colors : List M4ColorAttach) (ds : Option M4DsAttach) (initialLogToPhys : List Nat)
  | setSubpassMap (logToPhys : List Nat) (tileReadPhys : List Nat)
  | draw (opId colorWriteMask : Nat)
      (writesDepth writesStencil : Bool)
      (fullOverColorMask : Nat) (fullOverDepth fullOverStencil : Bool)
      (readsDepth readsStencil : Bool)
      (extSampled : List (Nat × Nat × Nat)) (tileReads : List Nat) (hasActiveQuery : Bool)
      (shaderTileInputs : Option (List (Nat × Nat)) := none)
  | partialClear (opId aspects cTag zTag sTag : Nat) (fullCov : Bool := false)
  | closePass (finalColorStores : List Nat) (finalDepthStore finalStencilStore : Nat)
  | computeBlit (opId srcTex srcAsp dstTex dstAsp : Nat) (fullOver : Bool) (valTag : Nat)
      (stageBit : Nat := 1) (srcSubMask : Nat := 0) (dstSubMask : Nat := 0)
  | query (opId : Nat)
  | readback (opId srcTex : Nat) (srcSub : Nat := 0) (srcSubMask : Nat := 0)
  | present (opId srcTex autoDs : Nat) (discardBb discardDs : Bool)
      (srcSub : Nat := 0) (srcSubMask : Nat := 0)
  deriving Repr, DecidableEq, Inhabited

structure LoweringTrace where
  initUndef : List (Nat × Nat) := []
  initMemoryless : List Nat := []
  liveOut : List (Nat × Nat × Nat) := []
  d3d9Ops : List D3d9Op := []
  metal4Ops : List Metal4Op := []
  deriving Repr, DecidableEq, Inhabited

end Dxmt9TbdrValidator
