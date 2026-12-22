/-!
# D3D9 `PresentParameters`, `CreateDevice` & `ResetEx` Validation Soundness (`R-VERIF-39`)

Single formal source of truth unifying the 3 previously parallel-owned present-parameter
validators (`src/d3d9/pe/d3d9_pe_factory.cpp`, `src/d3d9/pe/d3d9_pe_device_com_cold_helpers.inc.hpp`,
and `src/d3d9/core/core_present.cpp`):
- **R-VERIF-39.1**: Exact `SwapEffect` (`DISCARD=1`, `FLIP=2`, `COPY=3`, `FLIPEX=5` Ex-only),
  `BackBufferCount` bounds (`≤ 3` D3D9, `≤ 30` D3D9Ex, `≤ 1` for `COPY`), and
  `PresentationInterval` whitelist (`DEFAULT=0`, `ONE=1`, `TWO=2`, `THREE=4`, `FOUR=8`,
  `IMMEDIATE=0x80000000`).
- **R-VERIF-39.2**: `MultiSampleType ≠ NONE` requires `SwapEffect == DISCARD` and
  `MultiSampleQuality ≠ 0` requires `MultiSampleType ≠ NONE` (fixing the missing
  checks in `src/d3d9/core/core_present.cpp:76-97`!).
- **R-VERIF-39.3**: `ResetEx` fullscreen/windowed `D3DDISPLAYMODEEX` XOR rule,
  `BackBufferCount = 0 → 1` normalization, and `applyFullscreenMode` overrides.
-/

namespace Dxmt9Semantics.PresentParams

-- ============================================================================
-- 1. Constants & Tier-2 Result ADT (`R-VERIF-39.1`–`39.3`)
-- ============================================================================

def kSwapDiscard : Nat := 1
def kSwapFlip : Nat := 2
def kSwapCopy : Nat := 3
def kSwapFlipEx : Nat := 5

def kIntervalDefault : Nat := 0
def kIntervalOne : Nat := 1
def kIntervalTwo : Nat := 2
def kIntervalThree : Nat := 4
def kIntervalFour : Nat := 8
def kIntervalImmediate : Nat := 0x80000000

inductive PresentValidationResult where
  | ok
  | invalidSwapEffect
  | backBufferCountExceeded
  | copySwapBackBufferLimit
  | invalidPresentationInterval
  | multisampleRequiresDiscard
  | multisampleQualityWithoutType
  deriving DecidableEq, Repr

def isValidPresentationIntervalRaw (interval : Nat) : Bool :=
  interval == kIntervalDefault || interval == kIntervalOne ||
  interval == kIntervalTwo || interval == kIntervalThree ||
  interval == kIntervalFour || interval == kIntervalImmediate

def isValidSwapEffect (swapEffect : Nat) (extended : Bool) : Bool :=
  swapEffect == kSwapDiscard || swapEffect == kSwapFlip ||
  swapEffect == kSwapCopy || (extended && swapEffect == kSwapFlipEx)

def maxBackBufferCount (extended : Bool) : Nat :=
  if extended then 30 else 3

def normalizeBackBufferCount (rawCount : Nat) : Nat :=
  if rawCount == 0 then 1 else rawCount

/-- Applies the `d3d9.extraFrontbuffer` runtime knob without breaking the
    D3D9 `D3DSWAPEFFECT_COPY ⇒ BackBufferCount ≤ 1` invariant. -/
def effectiveBackBufferCountWithExtraFrontbuffer
    (swapEffect count : Nat) (extraFrontbuffer : Bool) : Nat :=
  if extraFrontbuffer && swapEffect != kSwapCopy && count < 3 then
    count + 1
  else
    count

/-- `IDirect3DDevice9Ex::SetMaximumFrameLatency` normalization contract
    (Wine `d3d9ex.c:4211-4222`, DXVK `d3d9_device.cpp:4249-4253`):
    - `0` resets to the D3D9Ex default latency (`3`)
    - `1..30` are accepted verbatim
    - `> 30` fails with `D3DERR_INVALIDCALL` (`none`). -/
def normalizeMaxFrameLatency (requested : Nat) : Option Nat :=
  if requested > 30 then none
  else if requested == 0 then some 3
  else some requested

/-- Pre-fix PE `SetMaximumFrameLatency` rejected `0` with `D3DERR_INVALIDCALL`. -/
def buggyMaxFrameLatencyRejectingZero (requested : Nat) : Option Nat :=
  if requested == 0 || requested > 30 then none else some requested

structure PresentParamsQuery where
  swapEffect : Nat
  backBufferCount : Nat
  presentationInterval : Nat
  multiSampleType : Nat
  multiSampleQuality : Nat
  extended : Bool
  deriving DecidableEq, Repr

/-- Unified D3D9 / D3D9Ex `PresentParameters` validator reflected to PE & Core. -/
def validatePresentParams (q : PresentParamsQuery) : PresentValidationResult :=
  if !isValidSwapEffect q.swapEffect q.extended then
    .invalidSwapEffect
  else if q.backBufferCount > maxBackBufferCount q.extended then
    .backBufferCountExceeded
  else if q.swapEffect == kSwapCopy && q.backBufferCount > 1 then
    .copySwapBackBufferLimit
  else if !isValidPresentationIntervalRaw q.presentationInterval then
    .invalidPresentationInterval
  else if q.multiSampleType != 0 && q.swapEffect != kSwapDiscard then
    .multisampleRequiresDiscard
  else if q.multiSampleType == 0 && q.multiSampleQuality != 0 then
    .multisampleQualityWithoutType
  else
    .ok

/-- Unified `ResetEx` / `CreateDeviceEx` fullscreen `D3DDISPLAYMODEEX` relation validator. -/
def validateResetExMode (windowed hasMode : Bool)
    (modeSize expectedModeSize modeW modeH ppW ppH : Nat) : Bool :=
  if hasMode && modeSize != expectedModeSize then false
  else if windowed == hasMode then false -- windowed => !hasMode, fullscreen => hasMode
  else if hasMode && (modeW != ppW || modeH != ppH) then false
  else true

-- ============================================================================
-- 2. Proved Theorems (`R-VERIF-39.1`–`39.3`)
-- ============================================================================

/-- **R-VERIF-39.1 (1)**: `D3DSWAPEFFECT_FLIPEX (5)` is rejected on D3D9 (`extended = false`)
    and allowed on D3D9Ex (`extended = true`), while `0`, `4` (`OVERLAY`), and `≥ 6` are
    always rejected. -/
theorem present_swap_effect_flipex_requires_d3d9ex (ext : Bool) :
    isValidSwapEffect kSwapFlipEx ext = ext ∧
    isValidSwapEffect 0 ext = false ∧
    isValidSwapEffect 4 ext = false ∧
    isValidSwapEffect 6 ext = false := by
  cases ext <;> decide

/-- **R-VERIF-39.1 (2)**: Every accepted `PresentParamsQuery` respects `BackBufferCount ≤ 3`
    (D3D9), `≤ 30` (D3D9Ex), and `≤ 1` for `D3DSWAPEFFECT_COPY`. -/
theorem present_backbuffer_count_bounds (q : PresentParamsQuery)
    (hOk : validatePresentParams q = .ok) :
    q.backBufferCount ≤ maxBackBufferCount q.extended ∧
    (q.swapEffect = kSwapCopy → q.backBufferCount ≤ 1) := by
  unfold validatePresentParams at hOk
  split at hOk
  · contradiction
  · split at hOk
    · contradiction
    · split at hOk
      · contradiction
      · rename_i _ hMax hCopy
        constructor
        · omega
        · intro hIsCopy
          simp only [hIsCopy, beq_self_eq_true, Bool.true_and, decide_eq_true_eq] at hCopy
          omega

/-- **R-VERIF-39.2 (1)**: Every accepted multisampled swapchain MUST use
    `D3DSWAPEFFECT_DISCARD (1)`! -/
theorem present_multisample_requires_discard (q : PresentParamsQuery)
    (hOk : validatePresentParams q = .ok) (hMs : q.multiSampleType ≠ 0) :
    q.swapEffect = kSwapDiscard := by
  unfold validatePresentParams at hOk
  split at hOk
  · contradiction
  · split at hOk
    · contradiction
    · split at hOk
      · contradiction
      · split at hOk
        · contradiction
        · split at hOk
          · contradiction
          · rename_i _ _ _ _ hMsRule
            simp only [Bool.and_eq_true, bne_iff_ne] at hMsRule
            by_cases hEq : q.swapEffect = kSwapDiscard
            · exact hEq
            · exact absurd ⟨hMs, hEq⟩ hMsRule

/-- **R-VERIF-39.2 (2)**: Every accepted non-multisampled swapchain MUST have
    `multiSampleQuality = 0`! -/
theorem present_multisample_quality_requires_type (q : PresentParamsQuery)
    (hOk : validatePresentParams q = .ok) (hNone : q.multiSampleType = 0) :
    q.multiSampleQuality = 0 := by
  unfold validatePresentParams at hOk
  split at hOk
  · contradiction
  · split at hOk
    · contradiction
    · split at hOk
      · contradiction
      · split at hOk
        · contradiction
        · split at hOk
          · contradiction
          · split at hOk
            · contradiction
            · rename_i _ _ _ _ _ hQual
              simp only [hNone, beq_self_eq_true, Bool.true_and, bne_iff_ne] at hQual
              by_cases hQ : q.multiSampleQuality = 0
              · exact hQ
              · exact absurd hQ hQual

/-- **R-VERIF-39.2 (3) — Negative Control (Core Validator Bug Refutation)**:
    Refutes pre-fix `core_present.cpp:76-97` which accepted `D3DSWAPEFFECT_FLIP + MSAA 2x`
    and `MSAA NONE + Quality 2`, diverging from PE `validatePresentParametersD3D`! -/
theorem buggy_core_present_missing_msaa_check_refuted :
    let qFlipMs : PresentParamsQuery :=
      { swapEffect := kSwapFlip, backBufferCount := 1, presentationInterval := kIntervalOne
      , multiSampleType := 2, multiSampleQuality := 0, extended := false }
    let qZeroQual : PresentParamsQuery :=
      { swapEffect := kSwapDiscard, backBufferCount := 1, presentationInterval := kIntervalOne
      , multiSampleType := 0, multiSampleQuality := 2, extended := false }
    validatePresentParams qFlipMs = .multisampleRequiresDiscard ∧
    validatePresentParams qZeroQual = .multisampleQualityWithoutType := by
  decide

/-- **R-VERIF-39.1 (3)**: Presentation interval whitelist is exact: accepts the 6 D3D9
    intervals and rejects invalid masks like `3`, `5`, `16`, `0xffffffff`. -/
theorem present_interval_exact_whitelist :
    isValidPresentationIntervalRaw kIntervalDefault = true ∧
    isValidPresentationIntervalRaw kIntervalOne = true ∧
    isValidPresentationIntervalRaw kIntervalTwo = true ∧
    isValidPresentationIntervalRaw kIntervalThree = true ∧
    isValidPresentationIntervalRaw kIntervalFour = true ∧
    isValidPresentationIntervalRaw kIntervalImmediate = true ∧
    isValidPresentationIntervalRaw 3 = false ∧
    isValidPresentationIntervalRaw 5 = false ∧
    isValidPresentationIntervalRaw 16 = false := by
  decide

/-- **R-VERIF-39.3 (1)**: `validateResetExMode` enforces strict `windowed ≠ hasMode` XOR,
    struct size match, and exact dimension match for fullscreen modes. -/
theorem resetex_mode_windowed_fullscreen_xor (windowed hasMode : Bool)
    (modeSize expSize modeW modeH ppW ppH : Nat)
    (hOk : validateResetExMode windowed hasMode modeSize expSize modeW modeH ppW ppH = true) :
    windowed ≠ hasMode ∧
    (hasMode = true → modeSize = expSize ∧ modeW = ppW ∧ modeH = ppH) := by
  unfold validateResetExMode at hOk
  split at hOk
  · contradiction
  · split at hOk
    · contradiction
    · split at hOk
      · contradiction
      · rename_i hSz hXor hDim
        constructor
        · intro hEq; simp [hEq] at hXor
        · intro hHas
          simp only [hHas, Bool.true_and, bne_iff_ne, Bool.or_eq_true] at hSz hDim
          refine ⟨?_, ?_, ?_⟩
          · by_cases h : modeSize = expSize
            · exact h
            · exact absurd h hSz
          · by_cases h : modeW = ppW
            · exact h
            · exact absurd (Or.inl h) hDim
          · by_cases h : modeH = ppH
            · exact h
            · exact absurd (Or.inr h) hDim

/-- **R-VERIF-39.3 (2)**: `normalizeBackBufferCount` always yields `≥ 1`, mapping `0 → 1`
    and preserving all positive counts. -/
theorem normalize_backbuffer_count_positive (raw : Nat) :
    normalizeBackBufferCount raw ≥ 1 ∧
    normalizeBackBufferCount 0 = 1 ∧
    (raw > 0 → normalizeBackBufferCount raw = raw) := by
  unfold normalizeBackBufferCount
  refine ⟨?_, by decide, ?_⟩
  · split <;> simp_all <;> omega
  · intro hPos
    have hNe : (raw == 0) = false := beq_false_of_ne (by omega)
    simp [hNe]

/-- **R-VERIF-39.4**: `effectiveBackBufferCountWithExtraFrontbuffer` NEVER
    violates `D3DSWAPEFFECT_COPY ⇒ BackBufferCount ≤ 1` and keeps counts
    within `[count, max count 3]`. -/
theorem extra_frontbuffer_preserves_copy_swap_effect_bound
    (swapEffect count : Nat) (extra : Bool) :
    (swapEffect = kSwapCopy → count ≤ 1 →
      effectiveBackBufferCountWithExtraFrontbuffer swapEffect count extra ≤ 1) ∧
    (count ≤ 3 →
      effectiveBackBufferCountWithExtraFrontbuffer swapEffect count extra ≤ 3) := by
  unfold effectiveBackBufferCountWithExtraFrontbuffer
  constructor
  · intro hCopy hLe
    subst hCopy
    simp [kSwapCopy]
    exact hLe
  · intro hLe
    by_cases hlt : count < 3
    · cases extra
      · simp [hlt]; omega
      · by_cases hcopy : swapEffect = kSwapCopy
        · simp [hlt, hcopy]; omega
        · have hne : (swapEffect != kSwapCopy) = true := by simp [bne_iff_ne, hcopy]
          simp [hlt, hne]; omega
    · simp [hlt]; omega

/-- **R-VERIF-39.5**: `normalizeMaxFrameLatency` maps `0 → some 3`, preserves
    `1..30`, rejects `> 30`, and always yields a value inside `[1, 30]`. -/
theorem normalize_max_frame_latency_exact (req : Nat) :
    normalizeMaxFrameLatency 0 = some 3 ∧
    (req > 30 ↔ normalizeMaxFrameLatency req = none) ∧
    (∀ v, normalizeMaxFrameLatency req = some v → 1 ≤ v ∧ v ≤ 30) := by
  refine ⟨by decide, ?_, ?_⟩
  · unfold normalizeMaxFrameLatency
    by_cases hgt : req > 30
    · simp [hgt]
    · by_cases h0 : req = 0
      · subst h0; simp
      · have h0b : (req == 0) = false := beq_false_of_ne h0
        simp [hgt, h0b]
  · intro v hv
    unfold normalizeMaxFrameLatency at hv
    split at hv
    · contradiction
    · split at hv
      · cases hv; omega
      · cases hv
        rename_i hle hne
        have : req ≠ 0 := by
          intro h0; subst h0; simp at hne
        omega

/-- **R-VERIF-39.5 (negative control)**: Refutes the pre-fix PE latency check
    that returned `D3DERR_INVALIDCALL` for `SetMaximumFrameLatency(0)`. -/
theorem buggy_max_frame_latency_rejecting_zero_refuted :
    buggyMaxFrameLatencyRejectingZero 0 = none ∧
    normalizeMaxFrameLatency 0 = some 3 ∧
    normalizeMaxFrameLatency 30 = some 30 ∧
    normalizeMaxFrameLatency 31 = none := by
  decide

def validatePresentParametersFlat
    (swapEffect backBufferCount presentationInterval multiSampleType multiSampleQuality : Nat)
    (extended : Bool) : PresentValidationResult :=
  validatePresentParams
    { swapEffect, backBufferCount, presentationInterval,
      multiSampleType, multiSampleQuality, extended }

theorem validatePresentParametersFlat_eq (q : PresentParamsQuery) :
    validatePresentParametersFlat q.swapEffect q.backBufferCount q.presentationInterval
      q.multiSampleType q.multiSampleQuality q.extended = validatePresentParams q := by
  rfl

end Dxmt9Semantics.PresentParams
