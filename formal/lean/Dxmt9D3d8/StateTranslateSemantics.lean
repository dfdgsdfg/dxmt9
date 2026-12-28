/-!
# D3D8 Stateless Translation Semantics (`F-D3D8-1.3`)

Pure `Init`/`Std` formalization tracing to `R-D3D8-1.1`, `2.1`, `2.3`, `6.1`,
`7.4`–`7.5`, `8.1`–`8.3`, and `10.1`–`10.2`.
-/

namespace Dxmt9D3d8.StateTranslate

-- SDK validation (`R-D3D8-1.1`)
def kDebugInfoMask : Nat := 0x80000000
def kSdkVersion80 : Nat := 120
def kSdkVersion81 : Nat := 220

def validateSdkVersion (sdkVersion : Nat) : Bool :=
  let v := sdkVersion &&& (0xFFFFFFFF ^^^ kDebugInfoMask)
  v == kSdkVersion80 || v == kSdkVersion81

-- WHQL flag inversion (`R-D3D8-2.1`)
def kWhqlFlag : Nat := 0x2

def translateWhqlFlags (flags : Nat) : Nat :=
  if (flags &&& kWhqlFlag) != 0 then 0 else kWhqlFlag

-- TSS <-> Sampler mapping (`R-D3D8-8.1`–`8.2`)
def translateTssToSampler (tss : Nat) : Option Nat :=
  match tss with
  | 13 => some 1   -- ADDRESSU
  | 14 => some 2   -- ADDRESSV
  | 15 => some 4   -- BORDERCOLOR
  | 16 => some 5   -- MAGFILTER
  | 17 => some 6   -- MINFILTER
  | 18 => some 7   -- MIPFILTER
  | 19 => some 8   -- MIPMAPLODBIAS
  | 20 => some 9   -- MAXMIPLEVEL
  | 21 => some 10  -- MAXANISOTROPY
  | 25 => some 3   -- ADDRESSW
  | _ => none

def samplerToTss (samp : Nat) : Option Nat :=
  match samp with
  | 1 => some 13
  | 2 => some 14
  | 3 => some 25
  | 4 => some 15
  | 5 => some 16
  | 6 => some 17
  | 7 => some 18
  | 8 => some 19
  | 9 => some 20
  | 10 => some 21
  | _ => none

-- D3D8 render state routing (`R-D3D8-8.3`)
inductive D3d8RsAction where
  | forwardToD3d9
  | mapZBiasToDepthBias
  | routeSwvpMethod
  | routeNPatchMode
  | shadowNoOp
  deriving DecidableEq, Repr

def classifyD3d8RenderState (rs : Nat) : D3d8RsAction :=
  match rs with
  | 47 => .mapZBiasToDepthBias
  | 153 => .routeSwvpMethod
  | 164 => .routeNPatchMode
  | 10 => .shadowNoOp   -- LINEPATTERN
  | 30 => .shadowNoOp   -- ZVISIBLE
  | 40 => .shadowNoOp   -- EDGEANTIALIAS
  | _ => .forwardToD3d9

-- Present parameters 8 -> 9 (`R-D3D8-2.3`)
def kSwapEffectCopy : Nat := 3
def kSwapEffectCopyVsync : Nat := 4
def kPresentIntervalOne : Nat := 1

structure PresentParams8 where
  swapEffect : Nat
  windowed : Bool
  flags : Nat
  fullscreenInterval : Nat
  deriving DecidableEq, Repr

structure PresentParams9 where
  swapEffect : Nat
  multiSampleQuality : Nat
  windowed : Bool
  flags : Nat
  presentationInterval : Nat
  deriving DecidableEq, Repr

def translatePresentParams8To9 (pp : PresentParams8) : PresentParams9 :=
  let isCopyVsync := pp.swapEffect == kSwapEffectCopyVsync
  let se9 := if isCopyVsync then kSwapEffectCopy else pp.swapEffect
  let pi9 := if !pp.windowed && isCopyVsync then kPresentIntervalOne else pp.fullscreenInterval
  { swapEffect := se9
  , multiSampleQuality := 0
  , windowed := pp.windowed
  , flags := pp.flags
  , presentationInterval := pi9
  }

/-- Negative control: leaves `D3DSWAPEFFECT_COPY_VSYNC` untranslated. -/
def buggyTranslatePresentParams (pp : PresentParams8) : PresentParams9 :=
  { swapEffect := pp.swapEffect
  , multiSampleQuality := 0
  , windowed := pp.windowed
  , flags := pp.flags
  , presentationInterval := pp.fullscreenInterval
  }

-- Caps clamping (`R-D3D8-10.1`)
def kVs11Version : Nat := 0xFFFE0101
def kPs14Version : Nat := 0xFFFF0104
def kCaps2CanAutoGenMipMap : Nat := 0x40000000

structure Caps9Summary where
  caps2 : Nat
  vsVersion : Nat
  psVersion : Nat
  maxVsConst : Nat
  deriving DecidableEq, Repr

structure Caps8Summary where
  caps2 : Nat
  vsVersion : Nat
  psVersion : Nat
  maxVsConst : Nat
  deriving DecidableEq, Repr

def clampCaps9To8 (c : Caps9Summary) : Caps8Summary :=
  { caps2 := c.caps2 &&& (0xFFFFFFFF ^^^ kCaps2CanAutoGenMipMap)
  , vsVersion := min c.vsVersion kVs11Version
  , psVersion := min c.psVersion kPs14Version
  , maxVsConst := min c.maxVsConst 256
  }

-- CopyRects 4-path pool dispatch (`R-D3D8-7.4`)
inductive PoolKind where
  | defaultPool  -- 0
  | managed      -- 1
  | systemMem    -- 2
  deriving DecidableEq, Repr

inductive CopyRectsPath where
  | updateSurface
  | stretchRectNone
  | getRenderTargetData
  | cpuLockRectCopy
  deriving DecidableEq, Repr

def dispatchCopyRectsPool (src dst : PoolKind) : CopyRectsPath :=
  match src, dst with
  | .systemMem, .defaultPool => .updateSurface
  | .defaultPool, .defaultPool => .stretchRectNone
  | .defaultPool, .systemMem => .getRenderTargetData
  | _, _ => .cpuLockRectCopy

-- SetRenderTarget NULL preservation (`R-D3D8-6.1`)
def planSetRenderTarget (curRt : Nat) (hasNewRt : Bool) (newRt : Nat) : Nat :=
  if hasNewRt then newRt else curRt

-- ============================================================================
-- Theorems (`F-D3D8-1.3`)
-- ============================================================================

theorem sdk_version_debug_bit_invariant (v : Nat) (_hv : v < 0x80000000) :
    validateSdkVersion (v ||| kDebugInfoMask) = validateSdkVersion v := by
  have hmask : (v ||| kDebugInfoMask) &&& (0xFFFFFFFF ^^^ kDebugInfoMask) =
      v &&& (0xFFFFFFFF ^^^ kDebugInfoMask) := by
    apply Nat.eq_of_testBit_eq
    intro i
    simp only [Nat.testBit_and, Nat.testBit_or, Nat.testBit_xor]
    by_cases hi : i = 31
    · subst hi
      have h1 : Nat.testBit kDebugInfoMask 31 = true := by decide
      have h2 : Nat.testBit 0xFFFFFFFF 31 = true := by decide
      simp [h1, h2]
    · have h0 : Nat.testBit kDebugInfoMask i = false := by
        have hk : kDebugInfoMask = 2 ^ 31 := by decide
        rw [hk, Nat.testBit_two_pow]
        simp [Ne.symm hi]
      simp [h0]
  unfold validateSdkVersion
  rw [hmask]

theorem sdk_version_accepts_80_and_81 :
    validateSdkVersion 120 = true ∧
    validateSdkVersion 220 = true ∧
    validateSdkVersion (220 ||| kDebugInfoMask) = true ∧
    validateSdkVersion 32 = false := by
  decide

theorem whql_involution (b : Bool) :
    let f := if b then kWhqlFlag else 0
    translateWhqlFlags (translateWhqlFlags f) = f := by
  cases b <;> decide

theorem tss_sampler_roundtrip :
    ∀ tss : Fin 32,
      (match translateTssToSampler tss.val with
      | some s => samplerToTss s == some tss.val
      | none => true) = true := by
  decide

theorem sampler_tss_roundtrip :
    ∀ s : Fin 16,
      (match samplerToTss s.val with
      | some tss => translateTssToSampler tss == some s.val
      | none => true) = true := by
  decide

theorem obsolete_rs_shadowed_not_forwarded :
    classifyD3d8RenderState 47 = .mapZBiasToDepthBias ∧
    classifyD3d8RenderState 153 = .routeSwvpMethod ∧
    classifyD3d8RenderState 164 = .routeNPatchMode ∧
    classifyD3d8RenderState 10 = .shadowNoOp ∧
    classifyD3d8RenderState 30 = .shadowNoOp ∧
    classifyD3d8RenderState 40 = .shadowNoOp := by
  decide

theorem pp8_never_emits_copy_vsync (pp : PresentParams8) :
    (translatePresentParams8To9 pp).swapEffect ≠ kSwapEffectCopyVsync := by
  unfold translatePresentParams8To9 kSwapEffectCopyVsync kSwapEffectCopy
  by_cases h : (pp.swapEffect == 4) = true
  · simp [h]
  · simp [h]
    exact fun heq => h (by simp [heq])

theorem pp8_zero_multisample_quality (pp : PresentParams8) :
    (translatePresentParams8To9 pp).multiSampleQuality = 0 := rfl

theorem pp8_fullscreen_copy_vsync_forces_interval_one (flags pi : Nat) :
    let pp : PresentParams8 := { swapEffect := kSwapEffectCopyVsync, windowed := false, flags := flags, fullscreenInterval := pi }
    (translatePresentParams8To9 pp).swapEffect = kSwapEffectCopy ∧
    (translatePresentParams8To9 pp).presentationInterval = kPresentIntervalOne := by
  simp [translatePresentParams8To9, kSwapEffectCopyVsync, kSwapEffectCopy, kPresentIntervalOne]

theorem buggy_pp8_copy_vsync_refuted :
    let pp : PresentParams8 := { swapEffect := kSwapEffectCopyVsync, windowed := false, flags := 0, fullscreenInterval := 0 }
    (buggyTranslatePresentParams pp).swapEffect = kSwapEffectCopyVsync := by
  decide

theorem caps8_clamps_versions_const_and_autogen (c : Caps9Summary) :
    let out := clampCaps9To8 c
    out.vsVersion ≤ kVs11Version ∧
    out.psVersion ≤ kPs14Version ∧
    out.maxVsConst ≤ 256 ∧
    (out.caps2 &&& kCaps2CanAutoGenMipMap) = 0 := by
  unfold clampCaps9To8
  refine ⟨Nat.min_le_right _ _, Nat.min_le_right _ _, Nat.min_le_right _ _, ?_⟩
  apply Nat.eq_of_testBit_eq
  intro i
  simp only [Nat.testBit_and, Nat.testBit_xor, Nat.zero_testBit]
  by_cases hi : i = 30
  · subst hi
    have h1 : Nat.testBit kCaps2CanAutoGenMipMap 30 = true := by decide
    have h2 : Nat.testBit 0xFFFFFFFF 30 = true := by decide
    simp [h1, h2]
  · have h0 : Nat.testBit kCaps2CanAutoGenMipMap i = false := by
      have hk : kCaps2CanAutoGenMipMap = 2 ^ 30 := by decide
      rw [hk, Nat.testBit_two_pow]
      simp [Ne.symm hi]
    simp [h0]

theorem set_rt_null_preserves_rt (curRt newRt : Nat) :
    planSetRenderTarget curRt false newRt = curRt := rfl

theorem copy_rects_dispatch_exact :
    dispatchCopyRectsPool .systemMem .defaultPool = .updateSurface ∧
    dispatchCopyRectsPool .defaultPool .defaultPool = .stretchRectNone ∧
    dispatchCopyRectsPool .defaultPool .systemMem = .getRenderTargetData ∧
    dispatchCopyRectsPool .systemMem .systemMem = .cpuLockRectCopy ∧
    dispatchCopyRectsPool .managed .managed = .cpuLockRectCopy := by
  decide

-- ============================================================================
-- Opt-In Fused `IDxmt9InternalD3D9Device` Tear-Off Equivalence (`F-D3D8-1.6`)
-- ============================================================================

def fusedTwoStepOk (step1Ok : Bool) (step1Err : Nat) (step2Ok : Bool) (step2Err : Nat) :
    (Bool × Nat × Bool) :=
  if step1Ok then
    if step2Ok then (true, 0, true) else (false, step2Err, true)
  else
    (false, step1Err, false)

theorem fused_two_step_short_circuits_on_first_failure
    (step1Err : Nat) (step2Ok : Bool) (step2Err : Nat) :
    fusedTwoStepOk false step1Err step2Ok step2Err = (false, step1Err, false) := by
  simp [fusedTwoStepOk]

def fusedSetRtDs (curRt : Nat) (hasNewRt : Bool) (newRt : Nat) (newDs : Nat) : Nat × Nat :=
  (planSetRenderTarget curRt hasNewRt newRt, newDs)

theorem fused_set_rt_ds_equiv_two_step (curRt : Nat) (hasNewRt : Bool) (newRt : Nat) (newDs : Nat) :
    fusedSetRtDs curRt hasNewRt newRt newDs =
      (if hasNewRt then newRt else curRt, newDs) ∧
    (hasNewRt = false → (fusedSetRtDs curRt hasNewRt newRt newDs).1 = curRt) := by
  cases hasNewRt <;> simp [fusedSetRtDs, planSetRenderTarget]

end Dxmt9D3d8.StateTranslate
