import Dxmt9Semantics.AirCacheFp16Semantics

/-!
# Shader Direct Constant Banks, Buffer Slots & Runtime ABI Sampler Masks (`F-SHADER-4.2`, `F-SHADER-4.3`)

Single source of truth for:
1. 11-bank direct VS float layout (`c0..c31` split into 4×8-reg sub-banks on
   Metal slots `{21, 2, 4, 29}`, `c32..c255` on slots `{22..28}`) and 7-bank
   direct PS float layout (slots `{6..12}`).
2. `decideVsBankUpload` / `decideVsDirectBankUpload` stale-safe upload policy.
3. Canonical VS (30 slots `< 30`) and PS (11 slots `< 13`) Metal buffer slots
   with proved pairwise disjointness.
4. Runtime ABI sampler mask normalization (`computeRuntimeAbiSamplerMasks`)
   guaranteeing `halfSampleSafeMask` disjointness from depth, shadow-compare,
   fetch4, and fused tile-input samplers.
-/

namespace Dxmt9Semantics.ShaderBankAbi

open Dxmt9Semantics.AirCacheFp16

-- ============================================================================
-- 1. VS/PS Direct Constant-Bank Layout & Bijection
-- ============================================================================

def kVsDirectBankCount : Nat := 11
def kVsDirectSubBankCount : Nat := 4
def kVsDirectSubBankRegs : Nat := 8
def kVsConstBankRegs : Nat := 32
def kPsConstBankCount : Nat := 7
def kPsConstBankDirectBaseSlot : Nat := 6

def vsDirectBankForReg (reg : Nat) : Nat :=
  if reg < 32 then reg >>> 3 else 3 + (reg >>> 5)

def vsDirectBankStartReg (bank : Nat) : Nat :=
  if bank < 4 then bank * 8 else (bank - 3) * 32

def vsDirectBankRegCount (bank : Nat) : Nat :=
  if bank < 4 then 8 else 32

def vsDirectBankLocalOffset (reg : Nat) : Nat :=
  if reg < 32 then reg &&& 7 else reg &&& 31

def vsDirectBankMetalSlot (bank : Nat) : Nat :=
  if bank == 0 then 21
  else if bank == 1 then 2
  else if bank == 2 then 4
  else if bank == 3 then 29
  else if bank == 4 then 22
  else if bank == 5 then 23
  else if bank == 6 then 24
  else if bank == 7 then 25
  else if bank == 8 then 26
  else if bank == 9 then 27
  else if bank == 10 then 28
  else 21

def vsDirectBankFullMask (bank : Nat) : Nat :=
  if bank < 4 then 0xff else 0xffffffff

def psDirectBankMetalSlot (bank : Nat) : Nat :=
  6 + bank

theorem vsDirectBank_bijection (r : Nat) (hr : r < 256) :
    let b := vsDirectBankForReg r
    let loc := vsDirectBankLocalOffset r
    b < kVsDirectBankCount ∧
    loc < vsDirectBankRegCount b ∧
    vsDirectBankStartReg b + loc = r := by
  have hsh3 : r >>> 3 = r / 8 := by rw [Nat.shiftRight_eq_div_pow]
  have hsh5 : r >>> 5 = r / 32 := by rw [Nat.shiftRight_eq_div_pow]
  have hand7 : r &&& 7 = r % 8 := by change r &&& (2 ^ 3 - 1) = r % 2 ^ 3; exact Nat.and_two_pow_sub_one_eq_mod r 3
  have hand31 : r &&& 31 = r % 32 := by change r &&& (2 ^ 5 - 1) = r % 2 ^ 5; exact Nat.and_two_pow_sub_one_eq_mod r 5
  unfold vsDirectBankForReg vsDirectBankLocalOffset vsDirectBankStartReg vsDirectBankRegCount
         kVsDirectBankCount
  rw [hsh3, hsh5, hand7, hand31]
  dsimp only
  by_cases h : r < 32
  · have hsub : r / 8 < 4 := by omega
    simp [h, hsub]; omega
  · have hnotSub : ¬(3 + r / 32 < 4) := by omega
    simp [h, hnotSub]; omega

-- ============================================================================
-- 2. Stale-Safe VS Bank Upload Decisions
-- ============================================================================

structure VsBankUploadDecision where
  useDummy : Bool
  needUpload : Bool
  floatCount : Nat
  uploadBytes : Nat
  deriving DecidableEq, Repr, BEq

def highestBitPosAux (mask : Nat) : Nat → Nat
  | 0 => 0
  | n + 1 => if ((mask >>> n) &&& 1) != 0 then n + 1 else highestBitPosAux mask n

def highestBitPos32 (mask : Nat) : Nat :=
  highestBitPosAux (mask &&& 0xffffffff) 32

def decideVsBankUpload (bankUsedMask bankStaleMask : Nat)
    (indexedOrUnknown bankEverWritten sliceValidInEpoch : Bool) (uploadedBytes : Nat) :
    VsBankUploadDecision :=
  let used32 := bankUsedMask &&& 0xffffffff
  if used32 == 0 then
    { useDummy := true, needUpload := false, floatCount := 0, uploadBytes := 0 }
  else if indexedOrUnknown && !bankEverWritten then
    { useDummy := true, needUpload := false, floatCount := 0, uploadBytes := 0 }
  else
    let fc := if indexedOrUnknown then 32 else highestBitPos32 used32
    let bytes := fc * 16
    let fresh := sliceValidInEpoch && uploadedBytes >= bytes && ((bankStaleMask &&& used32) == 0)
    { useDummy := false, needUpload := !fresh, floatCount := fc, uploadBytes := bytes }

def decideVsDirectBankUpload (bank bankUsedMask bankStaleMask : Nat)
    (indexedOrUnknown bankEverWritten sliceValidInEpoch : Bool) (uploadedBytes : Nat) :
    VsBankUploadDecision :=
  let used32 := bankUsedMask &&& 0xffffffff
  if used32 == 0 then
    { useDummy := true, needUpload := false, floatCount := 0, uploadBytes := 0 }
  else if indexedOrUnknown && !bankEverWritten then
    { useDummy := true, needUpload := false, floatCount := 0, uploadBytes := 0 }
  else
    let bankRegs := vsDirectBankRegCount bank
    let fc := if indexedOrUnknown then bankRegs else highestBitPos32 used32
    let bytes := fc * 16
    let fresh := sliceValidInEpoch && uploadedBytes >= bytes && ((bankStaleMask &&& used32) == 0)
    { useDummy := false, needUpload := !fresh, floatCount := fc, uploadBytes := bytes }

theorem decideVsBankUpload_never_skips_stale
    (usedMask staleMask uploadedBytes : Nat) (indexed everWritten sliceValid : Bool)
    (hUsed : (usedMask &&& 0xffffffff) ≠ 0)
    (hNotDummy : ¬(indexed = true ∧ everWritten = false))
    (hStale : (staleMask &&& (usedMask &&& 0xffffffff)) ≠ 0) :
    (decideVsBankUpload usedMask staleMask indexed everWritten sliceValid uploadedBytes).needUpload = true := by
  unfold decideVsBankUpload
  have hz : ((usedMask &&& 0xffffffff) == 0) = false := beq_false_of_ne hUsed
  have hnd : (indexed && !everWritten) = false := by
    cases indexed <;> cases everWritten <;> simp_all
  have hs : ((staleMask &&& (usedMask &&& 0xffffffff)) == 0) = false := beq_false_of_ne hStale
  simp [hz, hnd, hs]

theorem decideVsDirectBankUpload_never_skips_stale
    (bank usedMask staleMask uploadedBytes : Nat) (indexed everWritten sliceValid : Bool)
    (hUsed : (usedMask &&& 0xffffffff) ≠ 0)
    (hNotDummy : ¬(indexed = true ∧ everWritten = false))
    (hStale : (staleMask &&& (usedMask &&& 0xffffffff)) ≠ 0) :
    (decideVsDirectBankUpload bank usedMask staleMask indexed everWritten sliceValid uploadedBytes).needUpload = true := by
  unfold decideVsDirectBankUpload
  have hz : ((usedMask &&& 0xffffffff) == 0) = false := beq_false_of_ne hUsed
  have hnd : (indexed && !everWritten) = false := by
    cases indexed <;> cases everWritten <;> simp_all
  have hs : ((staleMask &&& (usedMask &&& 0xffffffff)) == 0) = false := beq_false_of_ne hStale
  simp [hz, hnd, hs]

-- ============================================================================
-- 3. Canonical Metal Buffer Slots & Pairwise Disjointness
-- ============================================================================

inductive MslBufferRole where
  | vsConsts       -- 0
  | vsIntConsts    -- 1
  | vsBank         -- 2
  | rawStream      -- 3
  | ffpVs          -- 4
  | drawVolatile   -- 5
  | psConsts       -- 6
  | psIntConsts    -- 7
  | psBank         -- 8
  | ffpPs          -- 9
  | samplerLodBias -- 10
  | fsVolatile     -- 11
  deriving DecidableEq, Repr, BEq

def mslVsStreamSlot (stream : Nat) : Nat :=
  if stream == 0 then 1 else 5 + stream

def canonicalBufferSlot (isVs : Bool) (role : MslBufferRole) (idx : Nat) : Option Nat :=
  if isVs then
    match role with
    | .vsConsts => some 0
    | .vsIntConsts => some 0
    | .vsBank => if idx < 11 then some (vsDirectBankMetalSlot idx) else none
    | .rawStream => if idx < 16 then some (mslVsStreamSlot idx) else none
    | .ffpVs => some 3
    | .drawVolatile => some 5
    | .psConsts => none
    | .psIntConsts => none
    | .psBank => none
    | .ffpPs => none
    | .samplerLodBias => none
    | .fsVolatile => none
  else
    match role with
    | .vsConsts => none
    | .vsIntConsts => none
    | .vsBank => none
    | .rawStream => none
    | .ffpVs => none
    | .drawVolatile => none
    | .psConsts => some 0
    | .psIntConsts => some 0
    | .psBank => if idx < 7 then some (psDirectBankMetalSlot idx) else none
    | .ffpPs => some 3
    | .samplerLodBias => some 4
    | .fsVolatile => some 5

def allVsBufferSlots : List Nat :=
  [0, 3, 5] ++ (List.range 16).map mslVsStreamSlot ++ (List.range 11).map vsDirectBankMetalSlot

def allPsBufferSlots : List Nat :=
  [0, 3, 4, 5] ++ (List.range 7).map psDirectBankMetalSlot

theorem vsBufferSlots_pairwise_disjoint_lt30 :
    allVsBufferSlots.Nodup ∧ allVsBufferSlots.all (· < 30) = true := by
  decide

theorem psBufferSlots_pairwise_disjoint_lt13 :
    allPsBufferSlots.Nodup ∧ allPsBufferSlots.all (· < 13) = true := by
  decide

-- ============================================================================
-- 4. Runtime ABI Sampler Mask Normalization
-- ============================================================================

structure RuntimeAbiSamplerMasks where
  usedSamplerMask : Nat
  sampledDepthTextureMask : Nat
  sampledDepthUsedMask : Nat
  shadowCompareUsedMask : Nat
  halfSampleSafeMask : Nat
  fetch4SamplerMask : Nat
  usesSamplerLodBias : Bool
  deriving DecidableEq, Repr, BEq

def computeRuntimeAbiSamplerMasks (isPixelStage : Bool)
    (rawUsedMask rawHalfSafe rawDepth rawShadow rawFetch4 fusedTileMask : Nat)
    (ctxLodBias : Bool) : RuntimeAbiSamplerMasks :=
  let fused16 := if isPixelStage then mask16 fusedTileMask else 0
  let used := mask16 rawUsedMask &&& (0xffff ^^^ fused16)
  let depthTex := if isPixelStage then normalizeSampledDepthMask rawDepth rawShadow 0xffff else 0
  let depthUsed := if isPixelStage then used &&& depthTex else 0
  let shadowUsed := if isPixelStage then used &&& mask16 rawShadow else 0
  let fetch4 := if isPixelStage then mask16 rawFetch4 else 0
  let halfSafe :=
    if isPixelStage then
      normalizeHalfSampleSafeMask rawHalfSafe rawDepth rawShadow rawFetch4 (0xffff ^^^ fused16)
    else 0
  let lodBias := isPixelStage && ctxLodBias && (used != 0)
  { usedSamplerMask := used
  , sampledDepthTextureMask := depthTex
  , sampledDepthUsedMask := depthUsed
  , shadowCompareUsedMask := shadowUsed
  , halfSampleSafeMask := halfSafe
  , fetch4SamplerMask := fetch4
  , usesSamplerLodBias := lodBias }

theorem computeRuntimeAbiSamplerMasks_vs_masks_zero
    (rawUsed rawHalf rawDepth rawShadow rawFetch4 fused : Nat) (ctxLod : Bool) :
    let m := computeRuntimeAbiSamplerMasks false rawUsed rawHalf rawDepth rawShadow rawFetch4 fused ctxLod
    m.sampledDepthTextureMask = 0 ∧
    m.sampledDepthUsedMask = 0 ∧
    m.shadowCompareUsedMask = 0 ∧
    m.halfSampleSafeMask = 0 ∧
    m.fetch4SamplerMask = 0 ∧
    m.usesSamplerLodBias = false := by
  simp [computeRuntimeAbiSamplerMasks]

private theorem testBit_mask16_eq (x : Nat) (s : Fin 16) :
    (mask16 x).testBit s.val = x.testBit s.val := by
  unfold mask16
  rw [Nat.testBit_and]
  have h16 : (0xffff : Nat).testBit s.val = true := by
    have : ∀ v : Fin 16, (0xffff : Nat).testBit v.val = true := by decide
    exact this s
  rw [h16, Bool.and_true]

private theorem testBit_inv16_eq (x : Nat) (s : Fin 16) :
    (0xffff ^^^ mask16 x).testBit s.val = !x.testBit s.val := by
  rw [Nat.testBit_xor]
  have h16 : (0xffff : Nat).testBit s.val = true := by
    have : ∀ v : Fin 16, (0xffff : Nat).testBit v.val = true := by decide
    exact this s
  rw [h16, Bool.true_xor, testBit_mask16_eq]

private theorem lt_16_bit_zero_eq {a b : Nat} (ha : a < 65536) (_hb : b < 65536)
    (h : ∀ s : Fin 16, (a.testBit s.val && b.testBit s.val) = false) :
    a &&& b = 0 := by
  apply Nat.eq_of_testBit_eq
  intro i
  rw [Nat.testBit_and, Nat.zero_testBit]
  by_cases hi : i < 16
  · exact h ⟨i, hi⟩
  · have ha0 : a.testBit i = false := Nat.testBit_lt_two_pow (by
      have : 2 ^ 16 ≤ 2 ^ i := Nat.pow_le_pow_right (by decide) (by omega)
      omega)
    simp [ha0]

private theorem lt_16_subset_eq {a b : Nat} (ha : a < 65536)
    (h : ∀ s : Fin 16, a.testBit s.val = true → b.testBit s.val = true) :
    a &&& b = a := by
  apply Nat.eq_of_testBit_eq
  intro i
  rw [Nat.testBit_and]
  by_cases hi : i < 16
  · cases hbi : a.testBit i
    · simp
    · simp [h ⟨i, hi⟩ hbi]
  · have ha0 : a.testBit i = false := Nat.testBit_lt_two_pow (by
      have : 2 ^ 16 ≤ 2 ^ i := Nat.pow_le_pow_right (by decide) (by omega)
      omega)
    simp [ha0]

theorem runtimeAbiSamplerMasks_disjoint_and_subset_sound
    (isPs : Bool) (rawUsed rawHalf rawDepth rawShadow rawFetch4 fused : Nat)
    (ctxLod : Bool) :
    let m := computeRuntimeAbiSamplerMasks isPs rawUsed rawHalf rawDepth rawShadow rawFetch4 fused ctxLod
    (m.halfSampleSafeMask &&& m.sampledDepthUsedMask = 0) ∧
    (m.halfSampleSafeMask &&& m.shadowCompareUsedMask = 0) ∧
    (m.halfSampleSafeMask &&& m.fetch4SamplerMask = 0) ∧
    (isPs = true → m.halfSampleSafeMask &&& mask16 fused = 0) ∧
    (m.shadowCompareUsedMask &&& m.sampledDepthUsedMask = m.shadowCompareUsedMask) ∧
    (m.sampledDepthUsedMask &&& m.usedSamplerMask = m.sampledDepthUsedMask) ∧
    (m.usesSamplerLodBias = true → isPs = true ∧ m.usedSamplerMask ≠ 0) := by
  have hm16_lt : ∀ x, mask16 x < 65536 := fun x => by
    unfold mask16
    exact Nat.lt_of_le_of_lt Nat.and_le_right (by decide)
  have hAnd_lt : ∀ x y, x < 65536 → x &&& y < 65536 := fun x y hx =>
    Nat.lt_of_le_of_lt Nat.and_le_left hx
  have hHalf_lt : ∀ rh d s f dec, normalizeHalfSampleSafeMask rh d s f dec < 65536 :=
    fun rh d s f dec => hAnd_lt _ _ (hAnd_lt _ _ (hm16_lt rh))
  have hDepth_lt : ∀ d s smp, normalizeSampledDepthMask d s smp < 65536 :=
    fun d s smp => hAnd_lt _ _ (hm16_lt _)
  dsimp only [computeRuntimeAbiSamplerMasks]
  cases isPs with
  | false =>
    simp
  | true =>
    simp only [↓reduceIte]
    have hUsed_lt : mask16 rawUsed &&& (0xffff ^^^ mask16 fused) < 65536 :=
      hAnd_lt _ _ (hm16_lt _)
    have hDepthUsed_lt :
        mask16 rawUsed &&& (0xffff ^^^ mask16 fused) &&&
          normalizeSampledDepthMask rawDepth rawShadow 0xffff < 65536 :=
      hAnd_lt _ _ hUsed_lt
    have hShadowUsed_lt :
        mask16 rawUsed &&& (0xffff ^^^ mask16 fused) &&& mask16 rawShadow < 65536 :=
      hAnd_lt _ _ hUsed_lt
    have hHalfBit : ∀ s : Fin 16,
        (normalizeHalfSampleSafeMask rawHalf rawDepth rawShadow rawFetch4
          (0xffff ^^^ mask16 fused)).testBit s.val =
        (rawHalf.testBit s.val &&
         !fused.testBit s.val &&
         !(rawDepth.testBit s.val || rawShadow.testBit s.val || rawFetch4.testBit s.val)) := by
      intro s
      unfold normalizeHalfSampleSafeMask
      rw [Nat.testBit_and, Nat.testBit_and, testBit_mask16_eq, testBit_mask16_eq,
          testBit_inv16_eq, testBit_inv16_eq, Nat.testBit_or, Nat.testBit_or]
    have hDepthTexBit : ∀ s : Fin 16,
        (normalizeSampledDepthMask rawDepth rawShadow 0xffff).testBit s.val =
        (rawDepth.testBit s.val || rawShadow.testBit s.val) := by
      intro s
      unfold normalizeSampledDepthMask
      rw [Nat.testBit_and, testBit_mask16_eq, testBit_mask16_eq, Nat.testBit_or]
      have h16 : (0xffff : Nat).testBit s.val = true := by
        have : ∀ v : Fin 16, (0xffff : Nat).testBit v.val = true := by decide
        exact this s
      rw [h16, Bool.and_true]
    refine ⟨?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
    · apply lt_16_bit_zero_eq (hHalf_lt ..) hDepthUsed_lt
      intro s
      rw [hHalfBit s, Nat.testBit_and, hDepthTexBit s]
      cases rawDepth.testBit s.val <;> cases rawShadow.testBit s.val <;> simp
    · apply lt_16_bit_zero_eq (hHalf_lt ..) hShadowUsed_lt
      intro s
      rw [hHalfBit s, Nat.testBit_and, testBit_mask16_eq]
      cases rawShadow.testBit s.val <;> simp
    · apply lt_16_bit_zero_eq (hHalf_lt ..) (hm16_lt rawFetch4)
      intro s
      rw [hHalfBit s, testBit_mask16_eq]
      cases rawFetch4.testBit s.val <;> simp
    · intro _
      apply lt_16_bit_zero_eq (hHalf_lt ..) (hm16_lt fused)
      intro s
      rw [hHalfBit s, testBit_mask16_eq]
      cases fused.testBit s.val <;> simp
    · apply lt_16_subset_eq hShadowUsed_lt
      intro s hs
      rw [Nat.testBit_and, testBit_mask16_eq, Bool.and_eq_true] at hs
      rw [Nat.testBit_and, hDepthTexBit s, hs.1, hs.2]; simp
    · apply lt_16_subset_eq hDepthUsed_lt
      intro s hs
      rw [Nat.testBit_and, Bool.and_eq_true] at hs
      exact hs.1
    · intro hlod
      simp only [Bool.and_eq_true, bne_iff_ne] at hlod
      exact ⟨trivial, hlod.2⟩

end Dxmt9Semantics.ShaderBankAbi
