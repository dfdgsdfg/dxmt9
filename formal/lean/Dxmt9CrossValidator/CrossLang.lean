import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.AirLang
import Dxmt9AirValidator.Parser
import Dxmt9AirValidator.Validator
import Dxmt9MslValidator.AbiContract
import Dxmt9MslValidator.AbiValidator
import Dxmt9MslValidator.MslAbi
import Dxmt9MslValidator.MslLang
import Dxmt9MslValidator.Parser
import Dxmt9MslValidator.MslValidator
import Dxmt9D3dbcValidator.D3dbcDecode
import Dxmt9D3dbcValidator.LowerValidator
import Dxmt9TbdrValidator.TbdrLang
import Dxmt9TbdrValidator.LoweringLang
import Dxmt9TbdrValidator.LoweringValidator
import Dxmt9TbdrValidator.PsCoordValidator
import Dxmt9TbdrValidator.FusionValidator

/-!
# Shader ↔ TBDR Cross-Domain Contract Types (`Dxmt9CrossValidator.CrossLang`)

Pure Lean 4 data types linking:
- `Dxmt9D3dbcValidator` (raw D3DBC decode & lowering)
- `Dxmt9AirValidator` (SSA IR ↔ Direct AIR)
- `Dxmt9MslValidator` (SSA IR ↔ Runtime ABI ↔ MSL)
- `Dxmt9TbdrValidator` (PS tile coord, multi-subpass fusion, Metal 4 lowering)
-/

namespace Dxmt9CrossValidator

open Dxmt9AirValidator
open Dxmt9MslValidator
open Dxmt9D3dbcValidator
open Dxmt9TbdrValidator

/-- Claimed shader usage summary consumed by TBDR pass planning and draw lowering. -/
structure ShaderUsageClaim where
  isVs : Bool := false
  samplerMask : Nat := 0
  psUsesDiscard : Bool := false
  psWritesDepth : Bool := false
  psWrittenColorMask : Nat := 0
  vsIsDirectNdcPassThrough : Bool := false
  vsPassthroughTexcoord : List Int := [-1, -1, -1, -1, -1, -1, -1, -1]
  fusedTilePairs : List (Nat × Nat) := []
  fragmentlessDepthOnly : Bool := false
  deriving Repr, DecidableEq, BEq, Inhabited

/-- TBDR draw / subpass context active when the shader is bound. -/
structure TbdrDrawCrossContext where
  colorWriteMask : Nat := 0
  fullOverColorMask : Nat := 0
  fullOverDepth : Bool := false
  physColorCount : Nat := 0
  logToPhys : List Nat := [255, 255, 255, 255, 255, 255, 255, 255]
  tileReadPhys : List Nat := []
  boundSampledTexMask : Nat := 0
  extSampledMask : Nat := 0
  hasDepthOrStencil : Bool := false
  deriving Repr, DecidableEq, BEq, Inhabited

/-- Cross-domain proof bundle linking all available shader and TBDR artifacts
    for one draw / subpass binding. -/
structure CrossBundle where
  usageClaim : ShaderUsageClaim := {}
  tbdrCtx : TbdrDrawCrossContext := {}
  drawOpId : Option Nat := none
  subpassIdx : Option Nat := none
  serialIr : Option IrModule := none
  d3dbcTrace : Option LowerTrace := none
  abiTrace : Option ParsedAbiTrace := none
  airTrace : Option ParsedTrace := none
  mslTrace : Option ParsedMslTrace := none
  loweringTrace : Option LoweringTrace := none
  psCoordTrace : Option PsCoordTrace := none
  fusionTrace : Option FusionTrace := none
  deriving Inhabited

def pairListEqSet (a b : List (Nat × Nat)) : Bool :=
  a.all (fun p => b.contains p) && b.all (fun p => a.contains p)

def irSamplerBit (isVs : Bool) (idx : Nat) : Nat :=
  if isVs then (if idx < 4 then 1 <<< (16 + idx) else 0)
  else (if idx < 16 then 1 <<< idx else 0)

def irFusedTilePairs (m : IrModule) : List (Nat × Nat) :=
  m.samplers.toList.filterMap fun sd =>
    match sd.fusedTileSlot with
    | some slot => some (sd.index, slot)
    | none => none

/-- Semantic 1:1 tile-read contract between serial texture sampling and fused
    on-chip tile-memory `[[color(k)]]` input reads. -/
def TileSample1To1Contract (O : ExtOracle) (env : RuntimeEnv)
    (fusedPairs : List (Nat × Nat)) : Prop :=
  ∀ s k req, (s, k) ∈ fusedPairs →
    req.samplerIdx = s →
    req.texType = .twoD →
    req.isDepth = false →
    req.isShadow = false →
    req.isHalf = false →
    req.kind ≠ .fetch4 →
    O.sampleTex req = env.tileColor k

def eqB {α : Type} [DecidableEq α] (a b : α) : Bool :=
  decide (a = b)

/-- Checks that `sdS` and `sdF` agree on everything except an allowed
    `none -> some k` tile-input specialization listed in `fusedPairs`. -/
def irFusedSamplerCompat (fusedPairs : List (Nat × Nat)) (sdS sdF : IrSamplerInfo) : Bool :=
  eqB sdS.index sdF.index &&
  eqB sdS.texType sdF.texType &&
  eqB sdS.isDepth sdF.isDepth &&
  eqB sdS.isShadow sdF.isShadow &&
  eqB sdS.isHalf sdF.isHalf &&
  (eqB sdS.fusedTileSlot sdF.fusedTileSlot ||
    match sdS.fusedTileSlot, sdF.fusedTileSlot with
    | none, some k =>
      fusedPairs.contains (sdS.index, k) &&
      eqB sdS.texType .twoD && !sdS.isDepth && !sdS.isShadow && !sdS.isHalf
    | _, _ => false)

def irFusedSamplersCompatible (fusedPairs : List (Nat × Nat))
    (sArr fArr : Array IrSamplerInfo) : Bool :=
  eqB sArr.size fArr.size &&
  (List.range sArr.size).all fun i =>
    match sArr[i]?, fArr[i]? with
    | some sdS, some sdF => irFusedSamplerCompat fusedPairs sdS sdF
    | _, _ => false

/-- Ensures no live instruction samples a newly fused tile sampler with `fetch4`
    or `float16` output scalar (where `evalIrSampleVal` differs between serial and fused). -/
def irFusedInstsCompatible (sIr fIr : IrModule) : Bool :=
  eqB sIr.insts fIr.insts &&
  sIr.insts.toList.all fun inst =>
    if inst.dead then true
    else match inst.payload with
      | .sampleTex sid kind _ _ _ _ _ _ =>
        match sIr.samplers[sid]?, fIr.samplers[sid]? with
        | some sdS, some sdF =>
          if eqB sdS.fusedTileSlot sdF.fusedTileSlot then true
          else !eqB kind .fetch4 && !eqB inst.ty.scalar .float16
        | _, _ => false
      | _ => true

def irFusedReplacementValid (sIr fIr : IrModule) (fusedPairs : List (Nat × Nat)) : Bool :=
  eqB sIr.isVs fIr.isVs &&
  eqB sIr.major fIr.major &&
  eqB sIr.minor fIr.minor &&
  eqB sIr.inputs fIr.inputs &&
  eqB sIr.outputs fIr.outputs &&
  eqB sIr.scratchCounts fIr.scratchCounts &&
  eqB sIr.defFloats fIr.defFloats &&
  eqB sIr.blocks fIr.blocks &&
  eqB sIr.extraVsPosField fIr.extraVsPosField &&
  eqB sIr.extraFsColorField fIr.extraFsColorField &&
  eqB sIr.outFieldCount fIr.outFieldCount &&
  eqB sIr.maxConstIdx fIr.maxConstIdx &&
  eqB sIr.hasRuntimeConstWrites fIr.hasRuntimeConstWrites &&
  eqB sIr.useDirectBanks fIr.useDirectBanks &&
  eqB sIr.useCompactInt fIr.useCompactInt &&
  eqB sIr.isRawBufferPull fIr.isRawBufferPull &&
  eqB sIr.vertexDefaultStride fIr.vertexDefaultStride &&
  eqB sIr.vertexStreamStrides fIr.vertexStreamStrides &&
  irFusedSamplersCompatible fusedPairs sIr.samplers fIr.samplers &&
  irFusedInstsCompatible sIr fIr

end Dxmt9CrossValidator