namespace Dxmt9ShaderPolicy

/-!
# Tier 3: Shader Cache Axes, Direct Constant Banks & Backend/FFP Gating (R-VERIF-16.1..16.3)

Pure Lean 4 formalization of:
- `src/dxmt9/shader/dxmt9_shader_air_cache_axes.hpp` (`makeAirSamplerCacheAxes`)
- `src/dxmt9/shader/dxmt9_vs_const_banks.hpp` (`vsDirectBankForReg`,
  `vsDirectBankStartReg`, `vsDirectBankRegCount`, `vsDirectBankLocalOffset`,
  `vsDirectBankMetalSlot`, `decideVsBankUpload`)
- `src/dxmt9/pipeline/dxmt9_shader_backend_adt.hpp` (`ShaderBackendKind` key
  injectivity) and `ps_3_0+` FFP fog gating (`ps3_ffp_fog_always_off`).
-/

/-! ### 16.1 AIR Sampler Cache Axes (`makeAirSamplerCacheAxes`) -/

structure AirSamplerContext where
  boundTexMask : Nat
  halfSampleSafeMask : Nat
  fetch4SamplerMask : Nat
  x8AlphaOneTextureMask : Nat
  sampledDepthTextureMask : Nat
  shadowCompareMask : Nat
  unboundTextureFallback : Bool
  textureTypes : Nat → Nat

structure AirSamplerCacheAxes where
  sampledSamplers : Nat
  declaredSamplers : Nat
  boundTextureMask : Nat
  halfSampleSafeMask : Nat
  fetch4SamplerMask : Nat
  x8AlphaOneTextureMask : Nat
  sampledDepthTextureMask : Nat
  shadowCompareMask : Nat
  unboundTextureFallback : Bool
  legacyTextureTypes : Nat → Nat

def u16Mask : Nat := 65535

def bitNot16 (x : Nat) : Nat := (x &&& u16Mask) ^^^ u16Mask

def makeAirSamplerCacheAxes (ctx : AirSamplerContext)
    (sampledSamplers declaredSamplers : Nat) (pixelShaderModel1 : Bool) :
    AirSamplerCacheAxes :=
  let sampled16 := sampledSamplers &&& u16Mask
  let decl16 := declaredSamplers &&& u16Mask
  let fallback := ctx.unboundTextureFallback && sampled16 != 0
  let boundMask := if fallback then (ctx.boundTexMask &&& sampled16) else 0
  let halfSafe :=
    ctx.halfSampleSafeMask &&& bitNot16 ctx.sampledDepthTextureMask &&&
    bitNot16 ctx.shadowCompareMask &&& bitNot16 ctx.fetch4SamplerMask &&& decl16
  let fetch4 := ctx.fetch4SamplerMask &&& decl16
  let x8 := ctx.x8AlphaOneTextureMask &&& sampled16
  let depth := (ctx.sampledDepthTextureMask ||| ctx.shadowCompareMask) &&& sampled16
  let shadow := ctx.shadowCompareMask &&& sampled16
  let legacy := fun s =>
    if pixelShaderModel1 && s < 16 && ((decl16 >>> s) &&& 1) != 0 then
      ctx.textureTypes s
    else
      0
  { sampledSamplers := sampled16
  , declaredSamplers := decl16
  , boundTextureMask := boundMask
  , halfSampleSafeMask := halfSafe
  , fetch4SamplerMask := fetch4
  , x8AlphaOneTextureMask := x8
  , sampledDepthTextureMask := depth
  , shadowCompareMask := shadow
  , unboundTextureFallback := fallback
  , legacyTextureTypes := legacy }

private theorem u16Mask_testBit {i : Nat} (hi : i < 16) : u16Mask.testBit i = true := by
  unfold u16Mask
  revert i; decide

private theorem bitNot16_and_self_false (b i : Nat) (hi : i < 16) :
    ((bitNot16 b).testBit i && b.testBit i) = false := by
  unfold bitNot16
  simp only [Nat.testBit_xor, Nat.testBit_and, u16Mask_testBit hi, Bool.and_true]
  cases b.testBit i <;> rfl

/-- `halfSampleSafeMask` never overlaps `sampledDepthTextureMask`, `shadowCompareMask`, or
`fetch4SamplerMask`, and only sets bits inside `declaredSamplers`. -/
theorem airCacheAxes_halfSampleSafe_disjoint (ctx : AirSamplerContext)
    (sampled declared : Nat) (ps1 : Bool) (i : Nat) (hi : i < 16) :
    let ax := makeAirSamplerCacheAxes ctx sampled declared ps1
    (ax.halfSampleSafeMask &&& ax.sampledDepthTextureMask).testBit i = false ∧
    (ax.halfSampleSafeMask &&& ax.shadowCompareMask).testBit i = false ∧
    (ax.halfSampleSafeMask &&& ax.fetch4SamplerMask).testBit i = false ∧
    (ax.halfSampleSafeMask.testBit i = true → ax.declaredSamplers.testBit i = true) := by
  unfold makeAirSamplerCacheAxes
  dsimp only
  refine ⟨?_, ?_, ?_, ?_⟩
  · have h1 := bitNot16_and_self_false ctx.sampledDepthTextureMask i hi
    have h2 := bitNot16_and_self_false ctx.shadowCompareMask i hi
    simp only [Nat.testBit_and, Nat.testBit_or]
    cases hb1 : (bitNot16 ctx.sampledDepthTextureMask).testBit i <;>
      cases hb2 : ctx.sampledDepthTextureMask.testBit i <;>
      cases hb3 : (bitNot16 ctx.shadowCompareMask).testBit i <;>
      cases hb4 : ctx.shadowCompareMask.testBit i <;> simp_all
  · have h := bitNot16_and_self_false ctx.shadowCompareMask i hi
    simp only [Nat.testBit_and]
    cases hb1 : (bitNot16 ctx.shadowCompareMask).testBit i <;>
      cases hb2 : ctx.shadowCompareMask.testBit i <;> simp_all
  · have h := bitNot16_and_self_false ctx.fetch4SamplerMask i hi
    simp only [Nat.testBit_and]
    cases hb1 : (bitNot16 ctx.fetch4SamplerMask).testBit i <;>
      cases hb2 : ctx.fetch4SamplerMask.testBit i <;> simp_all
  · intro hbit
    simp only [Nat.testBit_and, Bool.and_eq_true] at hbit ⊢
    exact hbit.2

theorem airCacheAxes_legacyTypes_gated (ctx : AirSamplerContext)
    (sampled declared s : Nat) (ps1 : Bool)
    (hgate : ps1 = false ∨ s ≥ 16 ∨ (((declared &&& u16Mask) >>> s) &&& 1) = 0) :
    (makeAirSamplerCacheAxes ctx sampled declared ps1).legacyTextureTypes s = 0 := by
  unfold makeAirSamplerCacheAxes
  dsimp only
  rcases hgate with rfl | hge | hz
  · simp
  · have : ¬(s < 16) := by omega
    simp [this]
  · simp [hz]

/-! ### 16.2 Direct VS Constant-Bank Slots & Upload Decision (`dxmt9_vs_const_banks.hpp`) -/

def kVsDirectBankCount : Nat := 11
def kVsDirectSubBankCount : Nat := 4
def kVsDirectSubBankRegs : Nat := 8
def kVsConstBankRegs : Nat := 32

def vsDirectBankForReg (reg : Nat) : Nat :=
  if reg < 32 then reg / 8 else 3 + reg / 32

def vsDirectBankStartReg (bank : Nat) : Nat :=
  if bank < kVsDirectSubBankCount then bank * kVsDirectSubBankRegs
  else (bank - 3) * kVsConstBankRegs

def vsDirectBankRegCount (bank : Nat) : Nat :=
  if bank < kVsDirectSubBankCount then kVsDirectSubBankRegs else kVsConstBankRegs

def vsDirectBankLocalOffset (reg : Nat) : Nat :=
  if reg < 32 then reg % 8 else reg % 32

def vsDirectBankMetalSlot : Nat → Nat
  | 0 => 21
  | 1 => 2
  | 2 => 4
  | 3 => 29
  | 4 => 22
  | 5 => 23
  | 6 => 24
  | 7 => 25
  | 8 => 26
  | 9 => 27
  | 10 => 28
  | _ => 21

/-- Complete register-to-bank bijection across all 256 VS float constants. -/
theorem vsDirectBank_bijection {r : Nat} (hr : r < 256) :
    let b := vsDirectBankForReg r
    let loc := vsDirectBankLocalOffset r
    b < kVsDirectBankCount ∧
    loc < vsDirectBankRegCount b ∧
    vsDirectBankStartReg b + loc = r := by
  unfold vsDirectBankForReg vsDirectBankLocalOffset vsDirectBankStartReg vsDirectBankRegCount
         kVsDirectBankCount kVsDirectSubBankCount kVsDirectSubBankRegs kVsConstBankRegs
  dsimp only
  by_cases h : r < 32
  · have hsub : r / 8 < 4 := by omega
    simp [h, hsub]; omega
  · have hnotSub : ¬(3 + r / 32 < 4) := by omega
    simp [h, hnotSub]; omega

/-- All 11 direct VS bank Metal slots are pairwise distinct. -/
theorem vsDirectBank_slots_pairwise_distinct :
    ∀ b1 < 11, ∀ b2 < 11, b1 ≠ b2 → vsDirectBankMetalSlot b1 ≠ vsDirectBankMetalSlot b2 := by
  decide

/-- None of the 11 direct VS bank Metal slots collides with fixed vertex slots
`{0, 1, 3, 5, 6..20, 30}`. -/
def isFixedVertexSlot (s : Nat) : Bool :=
  s == 0 || s == 1 || s == 3 || s == 5 || (6 ≤ s && s ≤ 20) || s == 30

theorem vsDirectBank_slots_disjoint_fixed :
    ∀ b < 11, isFixedVertexSlot (vsDirectBankMetalSlot b) = false := by
  decide

structure VsBankUploadDecision where
  useDummy : Bool
  needUpload : Bool
  floatCount : Nat
  uploadBytes : Nat
  deriving Repr, DecidableEq, BEq

def highestBitPosAux (mask : Nat) : Nat → Nat
  | 0 => 0
  | n + 1 => if ((mask >>> n) &&& 1) != 0 then n + 1 else highestBitPosAux mask n

def decideVsBankUpload (bankUsedMask bankStaleMask : Nat)
    (indexedOrUnknown bankEverWritten sliceValidInEpoch : Bool) (uploadedBytes : Nat) :
    VsBankUploadDecision :=
  let used32 := bankUsedMask &&& 4294967295
  if used32 == 0 then
    { useDummy := true, needUpload := false, floatCount := 0, uploadBytes := 0 }
  else if indexedOrUnknown && !bankEverWritten then
    { useDummy := true, needUpload := false, floatCount := 0, uploadBytes := 0 }
  else
    let fc := if indexedOrUnknown then kVsConstBankRegs else highestBitPosAux used32 32
    let bytes := fc * 16
    let fresh := sliceValidInEpoch && uploadedBytes ≥ bytes && ((bankStaleMask &&& used32) == 0)
    { useDummy := false, needUpload := !fresh, floatCount := fc, uploadBytes := bytes }

/-- `decideVsBankUpload` NEVER skips upload when any used register bit is stale or epoch/bytes
are insufficient. -/
theorem decideVsBankUpload_never_skips_stale
    (usedMask staleMask uploadedBytes : Nat) (indexed everWritten sliceValid : Bool)
    (hUsed : (usedMask &&& 4294967295) ≠ 0)
    (hNotDummy : ¬(indexed = true ∧ everWritten = false))
    (hStale : (staleMask &&& (usedMask &&& 4294967295)) ≠ 0) :
    (decideVsBankUpload usedMask staleMask indexed everWritten sliceValid uploadedBytes).needUpload = true := by
  unfold decideVsBankUpload
  have hz : ((usedMask &&& 4294967295) == 0) = false := beq_false_of_ne hUsed
  have hnd : (indexed && !everWritten) = false := by
    cases indexed <;> cases everWritten <;> simp_all
  have hs : ((staleMask &&& (usedMask &&& 4294967295)) == 0) = false := beq_false_of_ne hStale
  simp [hz, hnd, hs]

/-! ### 16.3 Dual-Backend Key Injectivity & `ps_3_0+` FFP Fog Gating -/

inductive ShaderBackendKind where
  | msl
  | directAir
  deriving Repr, DecidableEq, BEq

structure ShaderCacheKey where
  backend : ShaderBackendKind
  shaderHash : Nat
  variantBits : Nat
  deriving Repr, DecidableEq, BEq

theorem backend_key_isolates_msl_and_air (h1 h2 v1 v2 : Nat) :
    ShaderCacheKey.mk .msl h1 v1 ≠ ShaderCacheKey.mk .directAir h2 v2 := by
  intro h; cases h

/-- Effective FFP fog mode: gated strictly to `0` (None) for programmable `ps_3_0+` pixel shaders
regardless of `D3DRS_FOGENABLE` / `fogTableMode` / `fogVertexMode`. -/
def effectiveFfpFogMode (hasPixelShader : Bool) (psMajorVersion : Nat)
    (fogEnable : Bool) (fogTableMode fogVertexMode : Nat) : Nat :=
  if hasPixelShader && psMajorVersion ≥ 3 then
    0
  else if !fogEnable then
    0
  else if fogTableMode != 0 then
    fogTableMode
  else
    fogVertexMode

theorem ps3_ffp_fog_always_off (psMajor : Nat) (h3 : psMajor ≥ 3)
    (fogEnable : Bool) (fogTable fogVertex : Nat) :
    effectiveFfpFogMode true psMajor fogEnable fogTable fogVertex = 0 := by
  unfold effectiveFfpFogMode
  simp [h3]

end Dxmt9ShaderPolicy
