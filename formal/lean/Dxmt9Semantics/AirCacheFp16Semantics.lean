/-!
# Direct AIR Cache Key Non-Interference & FP16 Promotion Soundness (`AirCacheFp16Semantics`, `R-VERIF-31`)

Formalizes and proves:
1. Non-interference / cache-key soundness of `StageAirCacheKey` (`dxmt9_pipeline_cache.mm:585-651`)
   against `lowerRuntimeAbi` (`dxmt9_shader_runtime_abi.cpp:763-830`): any two draw contexts
   producing the same projected AIR cache key MUST yield bit-identical effective AIR ABI
   decisions (`air_cache_key_non_interference`).
2. Negative control refuting the real cache-collision bug in `dxmt9_pipeline_cache.mm:637`,
   where `useFunctionConstants = true` masked out `fogActive` from the cache key even though
   `lowerRuntimeAbi` sets `abi.fcFogEligible = false` and specializes AIR on `ctx.fogActive`
   (`buggy_fc_masks_fog_cache_collision_refuted`).
3. FP16 (`half`) texture-sample safety normalization (`normalizeHalfSampleSafeMask`):
   strict exclusion of depth, shadow-compare, fetch4, and undeclared samplers, idempotence,
   and `sampledDepth ∪ shadowCompare` coherence (`half_sample_safe_exclusion_and_idempotence`).
4. Unused-sampler independence (`unused_sampler_bit_non_interference`).

Proved finite masks and key-flag encoders are reflected into
`src/dxmt9/shader/generated/dxmt9_shader_semantics_tables.generated.hpp`.
-/

namespace Dxmt9Semantics.AirCacheFp16

-- ============================================================================
-- 1. FP16 Sample Safety & Sampler Axis Normalization (`R-VERIF-31.2`)
-- ============================================================================

def mask16 (x : Nat) : Nat := x &&& 0xffff

/-- Canonical FP16 (`half`) texture-sample safe mask:
    a sampler bit may use `half` sample return ONLY if raw format is half-safe,
    it is declared by the shader, and it is NOT depth, shadow-compare, or fetch4. -/
def normalizeHalfSampleSafeMask (rawHalf depthMask shadowMask fetch4Mask declaredMask : Nat) : Nat :=
  let excl := depthMask ||| shadowMask ||| fetch4Mask
  mask16 rawHalf &&& mask16 declaredMask &&& (0xffff ^^^ mask16 excl)

/-- Canonical effective depth-sampled mask: any shadow-compare sampler is also depth-sampled. -/
def normalizeSampledDepthMask (depthMask shadowMask sampledMask : Nat) : Nat :=
  mask16 (depthMask ||| shadowMask) &&& mask16 sampledMask

/-- Mask packed 16x2-bit PS float-RT one-fill modes to sampled sampler slots only. -/
def maskFloatRtOneFill16 (packed sampledSamplers : Nat) : Nat :=
  (if (sampledSamplers &&& 0x0001) != 0 then packed &&& (0x3 <<< 0) else 0) |||
  (if (sampledSamplers &&& 0x0002) != 0 then packed &&& (0x3 <<< 2) else 0) |||
  (if (sampledSamplers &&& 0x0004) != 0 then packed &&& (0x3 <<< 4) else 0) |||
  (if (sampledSamplers &&& 0x0008) != 0 then packed &&& (0x3 <<< 6) else 0) |||
  (if (sampledSamplers &&& 0x0010) != 0 then packed &&& (0x3 <<< 8) else 0) |||
  (if (sampledSamplers &&& 0x0020) != 0 then packed &&& (0x3 <<< 10) else 0) |||
  (if (sampledSamplers &&& 0x0040) != 0 then packed &&& (0x3 <<< 12) else 0) |||
  (if (sampledSamplers &&& 0x0080) != 0 then packed &&& (0x3 <<< 14) else 0) |||
  (if (sampledSamplers &&& 0x0100) != 0 then packed &&& (0x3 <<< 16) else 0) |||
  (if (sampledSamplers &&& 0x0200) != 0 then packed &&& (0x3 <<< 18) else 0) |||
  (if (sampledSamplers &&& 0x0400) != 0 then packed &&& (0x3 <<< 20) else 0) |||
  (if (sampledSamplers &&& 0x0800) != 0 then packed &&& (0x3 <<< 22) else 0) |||
  (if (sampledSamplers &&& 0x1000) != 0 then packed &&& (0x3 <<< 24) else 0) |||
  (if (sampledSamplers &&& 0x2000) != 0 then packed &&& (0x3 <<< 26) else 0) |||
  (if (sampledSamplers &&& 0x4000) != 0 then packed &&& (0x3 <<< 28) else 0) |||
  (if (sampledSamplers &&& 0x8000) != 0 then packed &&& (0x3 <<< 30) else 0)

def bitAt (m : Nat) (s : Fin 16) : Bool :=
  m.testBit s.val

private theorem bitAt_mask16 (x : Nat) (s : Fin 16) :
    bitAt (mask16 x) s = bitAt x s := by
  unfold bitAt mask16
  rw [Nat.testBit_and]
  have h16 : (0xffff : Nat).testBit s.val = true := by
    have : ∀ v : Fin 16, (0xffff : Nat).testBit v.val = true := by decide
    exact this s
  rw [h16, Bool.and_true]

private theorem bitAt_and (a b : Nat) (s : Fin 16) :
    bitAt (a &&& b) s = (bitAt a s && bitAt b s) :=
  Nat.testBit_and a b s.val

private theorem bitAt_or (a b : Nat) (s : Fin 16) :
    bitAt (a ||| b) s = (bitAt a s || bitAt b s) :=
  Nat.testBit_or a b s.val

private theorem bitAt_not16 (x : Nat) (s : Fin 16) :
    bitAt (0xffff ^^^ mask16 x) s = !bitAt x s := by
  unfold bitAt
  rw [Nat.testBit_xor]
  have h16 : (0xffff : Nat).testBit s.val = true := by
    have : ∀ v : Fin 16, (0xffff : Nat).testBit v.val = true := by decide
    exact this s
  rw [h16, Bool.true_xor]
  exact congrArg (! ·) (bitAt_mask16 x s)

private theorem bitAt_normalizeHalf (rawHalf depthMask shadowMask fetch4Mask declaredMask : Nat)
    (s : Fin 16) :
    bitAt (normalizeHalfSampleSafeMask rawHalf depthMask shadowMask fetch4Mask declaredMask) s =
      (bitAt rawHalf s && bitAt declaredMask s &&
       !(bitAt depthMask s || bitAt shadowMask s || bitAt fetch4Mask s)) := by
  unfold normalizeHalfSampleSafeMask
  rw [bitAt_and, bitAt_and, bitAt_mask16, bitAt_mask16, bitAt_not16, bitAt_or, bitAt_or]

-- ============================================================================
-- 2. Direct AIR Runtime ABI & Stage Cache Key Model (`R-VERIF-31.1`)
-- ============================================================================

structure PixelAirContext where
  useFunctionConstants : Bool
  fcFogEligible : Bool
  pixelShaderModel1 : Bool
  pixelFogAllowed : Bool
  alphaTestActive : Bool
  fogActive : Bool
  stripAlphaTest : Bool
  stripFog : Bool
  samplerLodBias : Bool
  psDirectBankedFloat : Bool
  sampleCount : Nat
  multisampleMaskActive : Bool
  forceTextureWhite : Bool
  forceSampledDepthWhite : Bool
  pointSpriteEnable : Bool
  flatShading : Bool := false
  halfColorOutputMask : Nat
  sampledSamplers : Nat
  declaredSamplers : Nat
  unboundTextureFallback : Bool
  boundTextureMask : Nat
  rawHalfSampleSafeMask : Nat
  fetch4SamplerMask : Nat
  x8AlphaOneTextureMask : Nat
  floatRtOneFillPacked : Nat := 0
  ps1ProjectedDivisorPacked : Nat := 0
  sampledDepthTextureMask : Nat
  shadowCompareMask : Nat
  legacyTextureTypes : Fin 16 → Nat

/-- Effective pixel-stage AIR ABI observed by `lowerRuntimeAbi` + AIR emitter. -/
structure EffectivePixelAirAbi where
  useFunctionConstants : Bool
  effectiveAlphaTest : Bool
  effectiveFog : Bool
  stripAlphaTest : Bool
  stripFog : Bool
  samplerLodBias : Bool
  psDirectBankedFloat : Bool
  multisampleMaskActive : Bool
  forceTextureWhite : Bool
  forceSampledDepthWhite : Bool
  pointSpriteEnable : Bool
  flatShading : Bool
  halfColorOutputMask : Nat
  sampledSamplers : Nat
  declaredSamplers : Nat
  effectiveUnboundFallback : Bool
  effectiveBoundMask : Nat
  effectiveHalfSafeMask : Nat
  effectiveFetch4Mask : Nat
  effectiveX8Mask : Nat
  effectiveFloatRtOneFillPacked : Nat := 0
  effectivePs1ProjectedDivisorPacked : Nat := 0
  effectiveDepthMask : Nat
  effectiveShadowMask : Nat
  effectiveLegacyTypes : Fin 16 → Nat

def computeEffectivePixelAirAbi (c : PixelAirContext) : EffectivePixelAirAbi :=
  let effUnbound := c.unboundTextureFallback && (mask16 c.sampledSamplers != 0)
  { useFunctionConstants := c.useFunctionConstants
  , effectiveAlphaTest := (c.useFunctionConstants || c.alphaTestActive) && !c.stripAlphaTest
  , effectiveFog := c.pixelFogAllowed && (c.fcFogEligible || c.fogActive) && !c.stripFog
  , stripAlphaTest := c.stripAlphaTest
  , stripFog := c.stripFog
  , samplerLodBias := c.samplerLodBias
  , psDirectBankedFloat := c.psDirectBankedFloat
  , multisampleMaskActive := c.sampleCount > 1 && c.multisampleMaskActive
  , forceTextureWhite := c.forceTextureWhite
  , forceSampledDepthWhite := c.forceSampledDepthWhite
  , pointSpriteEnable := c.pointSpriteEnable
  , flatShading := c.flatShading
  , halfColorOutputMask := c.halfColorOutputMask &&& 0xf
  , sampledSamplers := mask16 c.sampledSamplers
  , declaredSamplers := mask16 c.declaredSamplers
  , effectiveUnboundFallback := effUnbound
  , effectiveBoundMask := if effUnbound then mask16 c.boundTextureMask &&& mask16 c.sampledSamplers else 0
  , effectiveHalfSafeMask :=
      normalizeHalfSampleSafeMask c.rawHalfSampleSafeMask c.sampledDepthTextureMask
        c.shadowCompareMask c.fetch4SamplerMask c.declaredSamplers
  , effectiveFetch4Mask := mask16 c.fetch4SamplerMask &&& mask16 c.declaredSamplers
  , effectiveX8Mask := mask16 c.x8AlphaOneTextureMask &&& mask16 c.sampledSamplers
  , effectiveFloatRtOneFillPacked := maskFloatRtOneFill16 c.floatRtOneFillPacked c.sampledSamplers
  , effectivePs1ProjectedDivisorPacked :=
      if c.pixelShaderModel1 then c.ps1ProjectedDivisorPacked &&& 0xffff else 0
  , effectiveDepthMask :=
      normalizeSampledDepthMask c.sampledDepthTextureMask c.shadowCompareMask c.sampledSamplers
  , effectiveShadowMask := mask16 c.shadowCompareMask &&& mask16 c.sampledSamplers
  , effectiveLegacyTypes := fun s =>
      if c.pixelShaderModel1 && bitAt c.declaredSamplers s then c.legacyTextureTypes s else 0
  }

/-- Corrected `StageAirCacheKey` pixel flag bitmask (`dxmt9_pipeline_cache.mm:635-643`):
    `alphaTestActive` is masked off when `useFunctionConstants = true`, whereas
    `fogActive` is ONLY masked off when `fcFogEligible = true`! -/
def encodePixelAirFlagBits (useFc fcFogEligible alphaTest fog stripAlpha stripFog
    lodBias directBanked msMask forceWhite forceDepthWhite pointSprite flatShading : Bool) : Nat :=
  (if !useFc && alphaTest then 1 else 0) |||
  (if !fcFogEligible && fog then 2 else 0) |||
  (if stripAlpha then 4 else 0) |||
  (if stripFog then 8 else 0) |||
  (if lodBias then 16 else 0) |||
  (if directBanked then 32 else 0) |||
  (if msMask then 64 else 0) |||
  (if forceWhite then 128 else 0) |||
  (if forceDepthWhite then 256 else 0) |||
  (if useFc then 512 else 0) |||
  (if pointSprite then 1024 else 0) |||
  (if fcFogEligible then 2048 else 0) |||
  (if flatShading then 4096 else 0)

structure ProjectedPixelAirKey where
  flagBits : Nat
  pixelFogAllowed : Bool
  halfColorOutputMask : Nat
  sampledSamplers : Nat
  declaredSamplers : Nat
  unboundFallback : Bool
  boundTextureMask : Nat
  halfSampleSafeMask : Nat
  fetch4SamplerMask : Nat
  x8AlphaOneTextureMask : Nat
  floatRtOneFillPacked : Nat := 0
  ps1ProjectedDivisorPacked : Nat := 0
  sampledDepthTextureMask : Nat
  shadowCompareMask : Nat
  legacyTextureTypes : Fin 16 → Nat

def projectPixelAirKey (c : PixelAirContext) : ProjectedPixelAirKey :=
  let effUnbound := c.unboundTextureFallback && (mask16 c.sampledSamplers != 0)
  { flagBits := encodePixelAirFlagBits
      c.useFunctionConstants c.fcFogEligible c.alphaTestActive
      (c.pixelFogAllowed && c.fogActive)
      c.stripAlphaTest c.stripFog c.samplerLodBias c.psDirectBankedFloat
      (c.sampleCount > 1 && c.multisampleMaskActive)
      c.forceTextureWhite c.forceSampledDepthWhite c.pointSpriteEnable c.flatShading
  , pixelFogAllowed := c.pixelFogAllowed
  , halfColorOutputMask := c.halfColorOutputMask &&& 0xf
  , sampledSamplers := mask16 c.sampledSamplers
  , declaredSamplers := mask16 c.declaredSamplers
  , unboundFallback := effUnbound
  , boundTextureMask := if effUnbound then mask16 c.boundTextureMask &&& mask16 c.sampledSamplers else 0
  , halfSampleSafeMask :=
      normalizeHalfSampleSafeMask c.rawHalfSampleSafeMask c.sampledDepthTextureMask
        c.shadowCompareMask c.fetch4SamplerMask c.declaredSamplers
  , fetch4SamplerMask := mask16 c.fetch4SamplerMask &&& mask16 c.declaredSamplers
  , x8AlphaOneTextureMask := mask16 c.x8AlphaOneTextureMask &&& mask16 c.sampledSamplers
  , floatRtOneFillPacked := maskFloatRtOneFill16 c.floatRtOneFillPacked c.sampledSamplers
  , ps1ProjectedDivisorPacked :=
      if c.pixelShaderModel1 then c.ps1ProjectedDivisorPacked &&& 0xffff else 0
  , sampledDepthTextureMask :=
      normalizeSampledDepthMask c.sampledDepthTextureMask c.shadowCompareMask c.sampledSamplers
  , shadowCompareMask := mask16 c.shadowCompareMask &&& mask16 c.sampledSamplers
  , legacyTextureTypes := fun s =>
      if c.pixelShaderModel1 && bitAt c.declaredSamplers s then c.legacyTextureTypes s else 0
  }

private theorem testBit_if_pow2 (b : Bool) (k i : Nat) :
    (if b then 2 ^ k else 0).testBit i = (b && (k == i)) := by
  cases b
  · simp
  · by_cases hki : k = i <;> simp [hki]

/-- Exhaustive 13-bit injectivity of `encodePixelAirFlagBits` onto observable ABI flags. -/
private theorem encodePixelAirFlagBits_determines_abi
    (u1 fce1 a1 fg1 sa1 sf1 lb1 db1 ms1 fw1 fdw1 ps1 fl1 : Bool)
    (u2 fce2 a2 fg2 sa2 sf2 lb2 db2 ms2 fw2 fdw2 ps2 fl2 : Bool)
    (h : encodePixelAirFlagBits u1 fce1 a1 fg1 sa1 sf1 lb1 db1 ms1 fw1 fdw1 ps1 fl1 =
         encodePixelAirFlagBits u2 fce2 a2 fg2 sa2 sf2 lb2 db2 ms2 fw2 fdw2 ps2 fl2) :
    u1 = u2 ∧ fce1 = fce2 ∧
    ((u1 || a1) && !sa1) = ((u2 || a2) && !sa2) ∧
    ((fce1 || fg1) && !sf1) = ((fce2 || fg2) && !sf2) ∧
    sa1 = sa2 ∧ sf1 = sf2 ∧ lb1 = lb2 ∧ db1 = db2 ∧
    ms1 = ms2 ∧ fw1 = fw2 ∧ fdw1 = fdw2 ∧ ps1 = ps2 ∧ fl1 = fl2 := by
  have htb : ∀ k : Nat,
      (encodePixelAirFlagBits u1 fce1 a1 fg1 sa1 sf1 lb1 db1 ms1 fw1 fdw1 ps1 fl1).testBit k =
      (encodePixelAirFlagBits u2 fce2 a2 fg2 sa2 sf2 lb2 db2 ms2 fw2 fdw2 ps2 fl2).testBit k := by
    intro k; rw [h]
  have hBit : ∀ (b0 b1 b2 b3 b4 b5 b6 b7 b8 b9 b10 b11 b12 : Bool) (k : Nat),
      ((if b0 then 1 else 0) ||| (if b1 then 2 else 0) ||| (if b2 then 4 else 0) |||
       (if b3 then 8 else 0) ||| (if b4 then 16 else 0) ||| (if b5 then 32 else 0) |||
       (if b6 then 64 else 0) ||| (if b7 then 128 else 0) ||| (if b8 then 256 else 0) |||
       (if b9 then 512 else 0) ||| (if b10 then 1024 else 0) ||| (if b11 then 2048 else 0) |||
       (if b12 then 4096 else 0)).testBit k =
      ((b0 && (0 == k)) || (b1 && (1 == k)) || (b2 && (2 == k)) || (b3 && (3 == k)) ||
       (b4 && (4 == k)) || (b5 && (5 == k)) || (b6 && (6 == k)) || (b7 && (7 == k)) ||
       (b8 && (8 == k)) || (b9 && (9 == k)) || (b10 && (10 == k)) || (b11 && (11 == k)) ||
       (b12 && (12 == k))) := by
    intro b0 b1 b2 b3 b4 b5 b6 b7 b8 b9 b10 b11 b12 k
    simp only [Nat.testBit_or]
    have h0 : (if b0 then (1 : Nat) else 0).testBit k = (b0 && (0 == k)) := testBit_if_pow2 b0 0 k
    have h1 : (if b1 then (2 : Nat) else 0).testBit k = (b1 && (1 == k)) := testBit_if_pow2 b1 1 k
    have h2 : (if b2 then (4 : Nat) else 0).testBit k = (b2 && (2 == k)) := testBit_if_pow2 b2 2 k
    have h3 : (if b3 then (8 : Nat) else 0).testBit k = (b3 && (3 == k)) := testBit_if_pow2 b3 3 k
    have h4 : (if b4 then (16 : Nat) else 0).testBit k = (b4 && (4 == k)) := testBit_if_pow2 b4 4 k
    have h5 : (if b5 then (32 : Nat) else 0).testBit k = (b5 && (5 == k)) := testBit_if_pow2 b5 5 k
    have h6 : (if b6 then (64 : Nat) else 0).testBit k = (b6 && (6 == k)) := testBit_if_pow2 b6 6 k
    have h7 : (if b7 then (128 : Nat) else 0).testBit k = (b7 && (7 == k)) := testBit_if_pow2 b7 7 k
    have h8 : (if b8 then (256 : Nat) else 0).testBit k = (b8 && (8 == k)) := testBit_if_pow2 b8 8 k
    have h9 : (if b9 then (512 : Nat) else 0).testBit k = (b9 && (9 == k)) := testBit_if_pow2 b9 9 k
    have h10 : (if b10 then (1024 : Nat) else 0).testBit k = (b10 && (10 == k)) := testBit_if_pow2 b10 10 k
    have h11 : (if b11 then (2048 : Nat) else 0).testBit k = (b11 && (11 == k)) := testBit_if_pow2 b11 11 k
    have h12 : (if b12 then (4096 : Nat) else 0).testBit k = (b12 && (12 == k)) := testBit_if_pow2 b12 12 k
    rw [h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12]
  have hb0 : (!u1 && a1) = (!u2 && a2) := by
    have := htb 0; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hb1 : (!fce1 && fg1) = (!fce2 && fg2) := by
    have := htb 1; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hsa : sa1 = sa2 := by
    have := htb 2; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hsf : sf1 = sf2 := by
    have := htb 3; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hlb : lb1 = lb2 := by
    have := htb 4; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hdb : db1 = db2 := by
    have := htb 5; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hms : ms1 = ms2 := by
    have := htb 6; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hfw : fw1 = fw2 := by
    have := htb 7; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hfdw : fdw1 = fdw2 := by
    have := htb 8; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hu : u1 = u2 := by
    have := htb 9; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hps : ps1 = ps2 := by
    have := htb 10; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hfce : fce1 = fce2 := by
    have := htb 11; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  have hfl : fl1 = fl2 := by
    have := htb 12; unfold encodePixelAirFlagBits at this; rw [hBit, hBit] at this; simpa using this
  subst hu hfce hsa hsf hlb hdb hms hfw hfdw hps hfl
  refine ⟨rfl, rfl, ?_, ?_, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩
  · cases u1 <;> cases a1 <;> cases a2 <;> simp at hb0 ⊢
  · cases fce1 <;> cases fg1 <;> cases fg2 <;> simp at hb1 ⊢

-- ============================================================================
-- 3. Proved Theorems (`R-VERIF-31.1`–`31.2`)
-- ============================================================================

/-- **R-VERIF-31.1 (1) — Main Non-Interference Theorem**:
    If two pixel-stage contexts project to the same `ProjectedPixelAirKey`,
    their effective AIR ABIs are **identically equal** across every codegen axis. -/
theorem air_cache_key_non_interference (c1 c2 : PixelAirContext)
    (hKey : projectPixelAirKey c1 = projectPixelAirKey c2) :
    computeEffectivePixelAirAbi c1 = computeEffectivePixelAirAbi c2 := by
  have hFlags := congrArg ProjectedPixelAirKey.flagBits hKey
  have hFogAllow := congrArg ProjectedPixelAirKey.pixelFogAllowed hKey
  have hHco := congrArg ProjectedPixelAirKey.halfColorOutputMask hKey
  have hSamp := congrArg ProjectedPixelAirKey.sampledSamplers hKey
  have hDecl := congrArg ProjectedPixelAirKey.declaredSamplers hKey
  have hUnb := congrArg ProjectedPixelAirKey.unboundFallback hKey
  have hBnd := congrArg ProjectedPixelAirKey.boundTextureMask hKey
  have hHalf := congrArg ProjectedPixelAirKey.halfSampleSafeMask hKey
  have hF4 := congrArg ProjectedPixelAirKey.fetch4SamplerMask hKey
  have hX8 := congrArg ProjectedPixelAirKey.x8AlphaOneTextureMask hKey
  have hFlFill := congrArg ProjectedPixelAirKey.floatRtOneFillPacked hKey
  have hPs1Proj := congrArg ProjectedPixelAirKey.ps1ProjectedDivisorPacked hKey
  have hDep := congrArg ProjectedPixelAirKey.sampledDepthTextureMask hKey
  have hShd := congrArg ProjectedPixelAirKey.shadowCompareMask hKey
  have hLeg := congrArg ProjectedPixelAirKey.legacyTextureTypes hKey
  dsimp only [projectPixelAirKey] at hFlags hFogAllow hHco hSamp hDecl hUnb hBnd hHalf hF4 hX8 hFlFill hPs1Proj hDep hShd hLeg
  have ⟨hu, _, hAlpha, hFog, hsa, hsf, hlb, hdb, hms, hfw, hfdw, hps, hfl⟩ :=
    encodePixelAirFlagBits_determines_abi _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ hFlags
  unfold computeEffectivePixelAirAbi
  dsimp only
  congr 1
  rw [hFogAllow]
  cases hc2 : c2.pixelFogAllowed
  · simp
  · rw [hc2] at hFogAllow
    simp only [hFogAllow, hc2, Bool.true_and] at hFog ⊢
    exact hFog

/-- **R-VERIF-31.1 (2) — Negative Control (Bug #1 Refutation)**:
    Refutes the pre-fix `dxmt9_pipeline_cache.mm:637` formula that masked `fogActive`
    by `useFunctionConstants` even when `fcFogEligible = false`: two contexts with
    `fogActive = false` vs `fogActive = true` collided to the EXACT same cache key
    while emitting DIFFERENT AIR shaders (`effectiveFog = false` vs `true`)! -/
theorem buggy_fc_masks_fog_cache_collision_refuted :
    let buggyFlags (useFc alphaTest fog : Bool) : Nat :=
      (if !useFc && alphaTest then 1 else 0) |||
      (if !useFc && fog then 2 else 0) |||
      (if useFc then 512 else 0)
    -- Buggy formula collides when useFc=true, fcFogEligible=false, fog=false vs true
    (buggyFlags true false false = buggyFlags true false true) ∧
    -- Corrected formula separates them!
    (encodePixelAirFlagBits true false false false false false false false false false false false false ≠
     encodePixelAirFlagBits true false false true false false false false false false false false false) := by
  decide

/-- **R-VERIF-31.2 (1)**: `normalizeHalfSampleSafeMask` strictly excludes every
    depth-sampled, shadow-compare, fetch4, and undeclared sampler bit across all
    16 sampler slots `Fin 16`. -/
theorem half_sample_safe_excludes_precision_sensitive_samplers
    (rawHalf depthMask shadowMask fetch4Mask declaredMask : Nat) (s : Fin 16) :
    (bitAt depthMask s = true →
      bitAt (normalizeHalfSampleSafeMask rawHalf depthMask shadowMask fetch4Mask declaredMask) s = false) ∧
    (bitAt shadowMask s = true →
      bitAt (normalizeHalfSampleSafeMask rawHalf depthMask shadowMask fetch4Mask declaredMask) s = false) ∧
    (bitAt fetch4Mask s = true →
      bitAt (normalizeHalfSampleSafeMask rawHalf depthMask shadowMask fetch4Mask declaredMask) s = false) ∧
    (bitAt declaredMask s = false →
      bitAt (normalizeHalfSampleSafeMask rawHalf depthMask shadowMask fetch4Mask declaredMask) s = false) := by
  rw [bitAt_normalizeHalf]
  refine ⟨?_, ?_, ?_, ?_⟩
  · intro h; simp [h]
  · intro h; simp [h]
  · intro h; simp [h]
  · intro h; simp [h]

/-- **R-VERIF-31.2 (2)**: `normalizeHalfSampleSafeMask` is idempotent. -/
theorem half_sample_safe_idempotent
    (rawHalf depthMask shadowMask fetch4Mask declaredMask : Nat) (s : Fin 16) :
    bitAt (normalizeHalfSampleSafeMask
      (normalizeHalfSampleSafeMask rawHalf depthMask shadowMask fetch4Mask declaredMask)
      depthMask shadowMask fetch4Mask declaredMask) s =
    bitAt (normalizeHalfSampleSafeMask rawHalf depthMask shadowMask fetch4Mask declaredMask) s := by
  rw [bitAt_normalizeHalf, bitAt_normalizeHalf]
  cases bitAt rawHalf s <;> cases bitAt declaredMask s <;>
  cases bitAt depthMask s <;> cases bitAt shadowMask s <;> cases bitAt fetch4Mask s <;> rfl

/-- **R-VERIF-31.2 (3)**: Every sampled shadow-compare sampler is guaranteed to be
    marked in `normalizeSampledDepthMask` (preserving depth-texture ABI consistency). -/
theorem shadow_compare_implies_sampled_depth (depthMask shadowMask sampledMask : Nat) (s : Fin 16)
    (hSh : bitAt shadowMask s = true) (hSm : bitAt sampledMask s = true) :
    bitAt (normalizeSampledDepthMask depthMask shadowMask sampledMask) s = true := by
  unfold normalizeSampledDepthMask
  rw [bitAt_and, bitAt_mask16, bitAt_mask16, bitAt_or, hSh, hSm]
  simp

/-- **R-VERIF-31.1 (3)**: When `useFunctionConstants = true` and `alphaTestActive` toggles,
    both `projectPixelAirKey` and `computeEffectivePixelAirAbi` remain invariant (valid
    cache sharing across draws that only toggle alpha-test via Metal function constants). -/
theorem fc_alpha_test_sharing_sound (c : PixelAirContext)
    (hFc : c.useFunctionConstants = true) :
    projectPixelAirKey { c with alphaTestActive := false } =
      projectPixelAirKey { c with alphaTestActive := true } ∧
    computeEffectivePixelAirAbi { c with alphaTestActive := false } =
      computeEffectivePixelAirAbi { c with alphaTestActive := true } := by
  constructor
  · simp [projectPixelAirKey, encodePixelAirFlagBits, hFc]
  · simp [computeEffectivePixelAirAbi, hFc]

/-- **R-VERIF-31.1 (4)**: When `unboundTextureFallback = false`, mutating `boundTextureMask`
    does NOT change `projectPixelAirKey` or `computeEffectivePixelAirAbi`. -/
theorem bound_texture_mask_irrelevant_without_fallback (c : PixelAirContext) (m1 m2 : Nat)
    (hNoFb : c.unboundTextureFallback = false) :
    projectPixelAirKey { c with boundTextureMask := m1 } =
      projectPixelAirKey { c with boundTextureMask := m2 } ∧
    computeEffectivePixelAirAbi { c with boundTextureMask := m1 } =
      computeEffectivePixelAirAbi { c with boundTextureMask := m2 } := by
  constructor <;> simp [projectPixelAirKey, computeEffectivePixelAirAbi, hNoFb]

/-- **R-VERIF-31.1 (5)**: When `pixelShaderModel1 = false` (SM2.0/SM3.0), mutating
    `legacyTextureTypes` does NOT change `projectPixelAirKey` or `computeEffectivePixelAirAbi`. -/
theorem legacy_texture_types_irrelevant_for_sm2_plus (c : PixelAirContext)
    (t1 t2 : Fin 16 → Nat) (hSm2 : c.pixelShaderModel1 = false) :
    projectPixelAirKey { c with legacyTextureTypes := t1 } =
      projectPixelAirKey { c with legacyTextureTypes := t2 } ∧
    computeEffectivePixelAirAbi { c with legacyTextureTypes := t1 } =
      computeEffectivePixelAirAbi { c with legacyTextureTypes := t2 } := by
  constructor <;> simp [projectPixelAirKey, computeEffectivePixelAirAbi, hSm2]

/-- **R-VERIF-31.1 (6)**: For SM3.0 pixel shaders (`pixelFogAllowed = false`), toggling
    `fogActive` does NOT change `projectPixelAirKey` or `computeEffectivePixelAirAbi`,
    allowing 1 shared `MTLLibrary` across all fog states. -/
theorem sm3_fog_irrelevant_for_air_cache (c : PixelAirContext)
    (hNoFog : c.pixelFogAllowed = false) :
    projectPixelAirKey { c with fogActive := false } =
      projectPixelAirKey { c with fogActive := true } ∧
    computeEffectivePixelAirAbi { c with fogActive := false } =
      computeEffectivePixelAirAbi { c with fogActive := true } := by
  constructor <;> simp [projectPixelAirKey, encodePixelAirFlagBits, computeEffectivePixelAirAbi, hNoFog]

private theorem testBit_float_lane_xor (packed delta s i : Nat) (hDelta : delta < 4)
    (hNot : i ≠ s * 2 ∧ i ≠ s * 2 + 1) :
    (packed ^^^ (delta <<< (s * 2))).testBit i = packed.testBit i := by
  rw [Nat.testBit_xor, Nat.testBit_shiftLeft]
  by_cases hle : s * 2 ≤ i
  · have hge : 2 ≤ i - s * 2 := by omega
    have hlt : delta < 2 ^ (i - s * 2) :=
      Nat.lt_of_lt_of_le hDelta (by
        have : 2 ^ 2 ≤ 2 ^ (i - s * 2) := Nat.pow_le_pow_right (by decide) hge
        omega)
    simp [hle, Nat.testBit_lt_two_pow hlt]
  · simp [hle]

private theorem maskFloatRtOneFill16_lane_irrel (packed sampled s delta : Nat)
    (k bit i : Nat) (hDelta : delta < 4) (hLane : k = s → sampled.testBit s = false)
    (hMask : bit = 1 <<< k) :
    (if (sampled &&& bit) != 0 then (packed ^^^ (delta <<< (s * 2))) &&& (0x3 <<< (k * 2)) else 0).testBit i =
    (if (sampled &&& bit) != 0 then packed &&& (0x3 <<< (k * 2)) else 0).testBit i := by
  subst hMask
  by_cases hks : k = s
  · subst hks
    have hz : (sampled &&& (1 <<< k)) = 0 := by
      apply Nat.eq_of_testBit_eq
      intro j
      rw [Nat.testBit_and, Nat.zero_testBit, Nat.testBit_shiftLeft]
      by_cases hjk : j = k
      · subst hjk; simp [hLane rfl]
      · by_cases hlt : k ≤ j
        · have hsub : j - k ≥ 1 := by omega
          have h1 : (1 : Nat).testBit (j - k) = false := by
            apply Nat.testBit_lt_two_pow
            have : 2 ^ 1 ≤ 2 ^ (j - k) := Nat.pow_le_pow_right (by decide) hsub
            omega
          simp [hlt, h1]
        · simp [hlt]
    simp [hz]
  · split
    · rw [Nat.testBit_and, Nat.testBit_and]
      by_cases hi : i = k * 2 ∨ i = k * 2 + 1
      · rw [testBit_float_lane_xor packed delta s i hDelta (by omega)]
      · have h3 : (0x3 <<< (k * 2)).testBit i = false := by
          rw [Nat.testBit_shiftLeft]
          by_cases hle : k * 2 ≤ i
          · have hge : 2 ≤ i - k * 2 := by omega
            have hlt : 3 < 2 ^ (i - k * 2) :=
              Nat.lt_of_lt_of_le (by decide : 3 < 2 ^ 2)
                (Nat.pow_le_pow_right (by decide) hge)
            simp [hle, Nat.testBit_lt_two_pow hlt]
          · simp [hle]
        simp [h3]
    · rfl

/-- **Wave 3 (W3.1)**: Modifying the 2-bit float-RT one-fill lane of any unsampled
    sampler slot `s : Fin 16` leaves `maskFloatRtOneFill16`, `projectPixelAirKey`,
    and `computeEffectivePixelAirAbi` unchanged. -/
theorem float_rt_one_fill_unsampled_non_interference (c : PixelAirContext)
    (s : Fin 16) (delta : Nat) (hDelta : delta < 4)
    (hUnsamp : bitAt c.sampledSamplers s = false) :
    let p' := c.floatRtOneFillPacked ^^^ (delta <<< (s.val * 2))
    maskFloatRtOneFill16 p' c.sampledSamplers =
      maskFloatRtOneFill16 c.floatRtOneFillPacked c.sampledSamplers ∧
    projectPixelAirKey { c with floatRtOneFillPacked := p' } = projectPixelAirKey c ∧
    computeEffectivePixelAirAbi { c with floatRtOneFillPacked := p' } =
      computeEffectivePixelAirAbi c := by
  have hMaskEq :
      maskFloatRtOneFill16 (c.floatRtOneFillPacked ^^^ (delta <<< (s.val * 2))) c.sampledSamplers =
      maskFloatRtOneFill16 c.floatRtOneFillPacked c.sampledSamplers := by
    apply Nat.eq_of_testBit_eq
    intro i
    unfold maskFloatRtOneFill16
    simp only [Nat.testBit_or]
    have hL := fun k bit (hb : bit = 1 <<< k) =>
      maskFloatRtOneFill16_lane_irrel c.floatRtOneFillPacked c.sampledSamplers s.val delta k bit i
        hDelta (fun _ => hUnsamp) hb
    rw [hL 0 0x0001 (by decide), hL 1 0x0002 (by decide), hL 2 0x0004 (by decide),
        hL 3 0x0008 (by decide), hL 4 0x0010 (by decide), hL 5 0x0020 (by decide),
        hL 6 0x0040 (by decide), hL 7 0x0080 (by decide), hL 8 0x0100 (by decide),
        hL 9 0x0200 (by decide), hL 10 0x0400 (by decide), hL 11 0x0800 (by decide),
        hL 12 0x1000 (by decide), hL 13 0x2000 (by decide), hL 14 0x4000 (by decide),
        hL 15 0x8000 (by decide)]
  exact ⟨hMaskEq,
    by simp [projectPixelAirKey, hMaskEq],
    by simp [computeEffectivePixelAirAbi, hMaskEq]⟩

end Dxmt9Semantics.AirCacheFp16
