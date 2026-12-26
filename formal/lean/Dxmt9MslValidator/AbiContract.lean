import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang

/-!
# Certified Runtime ABI Contract — Mask Normalization & Resource Coverage (`F-SHADER-4.2`)

Formalizes `AbiInputConfig` and `AbiContractSummary`, mirroring
`drawshader::ShaderSourceContext` and `dxmt9::ir::IrAbiContract`. Proves
half-sample disjointness (`R-VERIF-31`) and resource-mask coverage soundness.
-/

namespace Dxmt9MslValidator

open Dxmt9AirValidator

/-- Pure POD projection of `ShaderSourceContext` + stage metadata consumed by
    `lowerRuntimeAbi`. -/
structure AbiInputConfig where
  isVs : Bool
  major : Nat
  isRawBufferPull : Bool
  useDirectBanks : Bool
  useCompactInt : Bool
  useFunctionConstants : Bool
  forceWhiteSamplerMask : Nat
  boundTextureMask : Nat
  sampledDepthMask : Nat
  shadowCompareMask : Nat
  halfSampleSafeMask : Nat
  fetch4SamplerMask : Nat
  x8AlphaOneMask : Nat
  floatRtOneFillPacked : Nat := 0
  flipSample2D : Bool
  samplerLodBias : Bool
  fusedTileInputCount : Nat
  fusedTilePairs : List (Nat × Nat) -- (samplerIdx, logicalSlot)
  flipY : Bool
  halfPixelFixup : Bool
  clipPlaneMask : Nat
  clampPointSize : Bool
  alphaTestActive : Bool
  fogActive : Bool
  fogMode : Nat
  colorOutputCount : Nat
  halfColorOutputMask : Nat
  writesDepth : Bool
  multisampleMaskActive : Bool
  hasPointCoordInput : Bool
  ditherTargetPacked : Nat := 0
  deriving DecidableEq, Repr, BEq, Inhabited

/-- Summary extracted from `dxmt9::ir::IrAbiContract`. -/
structure AbiContractSummary where
  usedSamplerMask : Nat
  sampledDepthUsedMask : Nat
  shadowCompareUsedMask : Nat
  fetch4SamplerMask : Nat
  halfSampleSafeMask : Nat
  usedVsBankMask : Nat
  usedPsBankMask : Nat
  usesFsVolatile : Bool
  usesDrawVolatile : Bool
  usesSamplerLodBias : Bool
  useFunctionConstants : Bool
  writesDepth : Bool
  multisampleMaskActive : Bool
  colorOutputCount : Nat
  halfColorOutputMask : Nat
  deriving DecidableEq, Repr, BEq, Inhabited

def fusedTileMaskOf (pairs : List (Nat × Nat)) : Nat :=
  pairs.foldl (fun acc (s, _) => if s < 16 then acc ||| (1 <<< s) else acc) 0

def bitSetAt (mask s : Nat) : Bool :=
  ((mask >>> s) &&& 1) != 0

def checkAbiInstCoverage (ir : IrModule) (abi : AbiContractSummary) (inst : IrInst) : Bool :=
  if inst.dead then true
  else match inst.payload with
    | .sampleTex sid kind _ _ _ _ _ _ _ _ =>
      match ir.samplers[sid]? with
      | none => false
      | some sd =>
        if sd.fusedTileSlot.isSome then true
        else
          bitSetAt abi.usedSamplerMask sd.index &&
          (if kind == .fetch4 then bitSetAt abi.fetch4SamplerMask sd.index else true) &&
          (if sd.isDepth then bitSetAt abi.sampledDepthUsedMask sd.index else true) &&
          (if sd.isShadow then bitSetAt abi.shadowCompareUsedMask sd.index else true)
    | .loadConstFloat idx relOpt =>
      let isDef := !ir.hasRuntimeConstWrites && !relOpt.isSome &&
                   (lookupDefFloat ir.defFloats idx).isSome
      if isDef || !ir.useDirectBanks then true
      else if ir.isVs then
        match relOpt with
        | some _ => (List.range 11).all (fun b => bitSetAt abi.usedVsBankMask b)
        | none =>
          let c := min idx ir.maxConstIdx
          bitSetAt abi.usedVsBankMask (vsDirectBankForReg (UInt32.ofNat c)).toNat
      else
        match relOpt with
        | some _ => (List.range 7).all (fun b => bitSetAt abi.usedPsBankMask b)
        | none =>
          let c := min idx ir.maxConstIdx
          bitSetAt abi.usedPsBankMask (c / 32)
    | .loadRuntimeUniform .fsVolatile _ _ => abi.usesFsVolatile
    | .loadRuntimeUniform .drawVolatile _ _ => abi.usesDrawVolatile
    | .loadRuntimeUniform .samplerLodBias _ _ => abi.usesSamplerLodBias
    | .loadConstBool _ => if ir.isVs then abi.usesDrawVolatile else abi.usesFsVolatile
    | .loadFunctionConstant _ => abi.useFunctionConstants
    | _ => true

def validateAbiContractWithReason (cfg : AbiInputConfig) (midIr : IrModule)
    (abi : AbiContractSummary) : Except String Unit :=
  let fusedMask := fusedTileMaskOf cfg.fusedTilePairs
  if midIr.isVs != cfg.isVs then .error "abi contract stage mismatch"
  else if (abi.halfSampleSafeMask &&& abi.sampledDepthUsedMask) != 0 then
    .error "abi halfSampleSafeMask overlaps sampledDepthUsedMask"
  else if (abi.halfSampleSafeMask &&& abi.shadowCompareUsedMask) != 0 then
    .error "abi halfSampleSafeMask overlaps shadowCompareUsedMask"
  else if (abi.halfSampleSafeMask &&& abi.fetch4SamplerMask) != 0 then
    .error "abi halfSampleSafeMask overlaps fetch4SamplerMask"
  else if (abi.halfSampleSafeMask &&& fusedMask) != 0 then
    .error "abi halfSampleSafeMask overlaps fusedTileInputSamplers"
  else if (abi.shadowCompareUsedMask &&& abi.sampledDepthUsedMask) != abi.shadowCompareUsedMask then
    .error "abi shadowCompareUsedMask must be subset of sampledDepthUsedMask"
  else if !cfg.isVs && cfg.colorOutputCount != abi.colorOutputCount then
    .error "abi colorOutputCount mismatch"
  else if !cfg.isVs && abi.halfColorOutputMask >= (1 <<< abi.colorOutputCount) then
    .error "abi halfColorOutputMask exceeds colorOutputCount"
  else if cfg.writesDepth != abi.writesDepth then
    .error "abi writesDepth mismatch"
  else if cfg.multisampleMaskActive != abi.multisampleMaskActive then
    .error "abi multisampleMaskActive mismatch"
  else if cfg.multisampleMaskActive && !abi.usesFsVolatile then
    .error "abi multisampleMaskActive requires usesFsVolatile"
  else if cfg.useFunctionConstants != abi.useFunctionConstants then
    .error "abi useFunctionConstants mismatch"
  else if cfg.alphaTestActive && !abi.usesFsVolatile then
    .error "abi alphaTestActive requires usesFsVolatile"
  else if cfg.samplerLodBias && !abi.usesSamplerLodBias then
    .error "abi samplerLodBias requires usesSamplerLodBias"
  else if !midIr.insts.toList.all (checkAbiInstCoverage midIr abi) then
    .error "abi contract missing resource mask coverage for live ir instruction"
  else
    .ok ()

def validateAbiContract (cfg : AbiInputConfig) (midIr : IrModule)
    (abi : AbiContractSummary) : Bool :=
  match validateAbiContractWithReason cfg midIr abi with
  | .ok () => true
  | .error _ => false

private theorem validateAbiContract_ok_iff (cfg : AbiInputConfig) (midIr : IrModule)
    (abi : AbiContractSummary) :
    validateAbiContract cfg midIr abi = true ↔ validateAbiContractWithReason cfg midIr abi = .ok () := by
  unfold validateAbiContract
  cases validateAbiContractWithReason cfg midIr abi <;> simp

private theorem eq_of_bne_false {α : Type} [BEq α] [LawfulBEq α] {a b : α}
    (h : (a != b) = false) : a = b := by
  cases hb : (a == b) with
  | true => exact beq_iff_eq.mp hb
  | false => simp [bne, hb] at h

private theorem not_eq_true_of_if_error {c : Bool} {msg : String} {rest : Except String Unit}
    (h : (if c = true then Except.error msg else rest) = Except.ok ()) :
    c = false ∧ rest = Except.ok () := by
  cases c with
  | true => simp at h
  | false => exact ⟨rfl, h⟩

theorem abiContract_halfSample_disjoint_sound (cfg : AbiInputConfig) (midIr : IrModule)
    (abi : AbiContractSummary) (h : validateAbiContract cfg midIr abi = true) :
    (abi.halfSampleSafeMask &&& abi.sampledDepthUsedMask) = 0 ∧
    (abi.halfSampleSafeMask &&& abi.shadowCompareUsedMask) = 0 ∧
    (abi.halfSampleSafeMask &&& abi.fetch4SamplerMask) = 0 ∧
    (abi.halfSampleSafeMask &&& fusedTileMaskOf cfg.fusedTilePairs) = 0 := by
  have hOk := (validateAbiContract_ok_iff cfg midIr abi).mp h
  unfold validateAbiContractWithReason at hOk
  dsimp only at hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨h1, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨h2, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨h3, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨h4, _⟩ := not_eq_true_of_if_error hOk
  exact ⟨eq_of_bne_false h1, eq_of_bne_false h2, eq_of_bne_false h3, eq_of_bne_false h4⟩

theorem abiContract_resource_coverage_sound (cfg : AbiInputConfig) (midIr : IrModule)
    (abi : AbiContractSummary) (h : validateAbiContract cfg midIr abi = true) :
    (∀ inst ∈ midIr.insts.toList, checkAbiInstCoverage midIr abi inst = true) ∧
    (abi.shadowCompareUsedMask &&& abi.sampledDepthUsedMask) = abi.shadowCompareUsedMask := by
  have hOk := (validateAbiContract_ok_iff cfg midIr abi).mp h
  unfold validateAbiContractWithReason at hOk
  dsimp only at hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨hSh, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨_, hOk⟩ := not_eq_true_of_if_error hOk
  have ⟨hCov, _⟩ := not_eq_true_of_if_error hOk
  have hAll : midIr.insts.toList.all (checkAbiInstCoverage midIr abi) = true := by
    cases ha : midIr.insts.toList.all (checkAbiInstCoverage midIr abi) <;> rw [ha] at hCov <;> simp at hCov ⊢
  exact ⟨List.all_eq_true.mp hAll, eq_of_bne_false hSh⟩

end Dxmt9MslValidator
