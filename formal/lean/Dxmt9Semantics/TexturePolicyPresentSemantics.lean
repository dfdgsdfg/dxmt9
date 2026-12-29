/-!
# Texture Promotion Lattice, Present Pacing ADT & `MTLHeap` Pool Lifecycle (`F-BACK-3.1`, `3.3`, `3.4`)

Formal-First models and proofs for:
- `F-BACK-3.1`: Texture `MTLTextureUsage` (`ShaderRead`, `RenderTarget`, `PixelFormatView`)
  monotone join-semilattice (`promoteUsage(cur, req) = cur ⊔ req`), idempotence,
  capability preservation, and active RT-vs-SR feedback-loop classification.
- `F-BACK-3.3`: Total Present acquire/pacing policy ADT over
  `(PresentInterval, OverrideInterval, DisableVsync, LayerDisplaySync, Headless)`
  plus bounded `presentOrdinalBoundaryTarget` frame-latency accounting.
- `F-BACK-3.4`: `MTLHeap` three-tier pool partition (`PrivateTexture`, `SharedTextureUm`,
  `SharedBuffer`) with usage/footprint gating (`≤ 64 KiB`, `Managed` buffer `≤ 16 KiB`,
  excluding RT/DS/Dynamic) and deferred reclamation waterline predicate
  (`liveMembers == 0 ∧ lastUsedSeq ≤ completedSeq`).
-/

namespace Dxmt9Semantics.TexturePolicyPresent

-- ============================================================================
-- F-BACK-3.1: Texture Usage Join-Semilattice & Feedback-Loop Classification
-- ============================================================================

/-- Finite product representing the 3 orthogonal Metal texture capability bits
    tracked during usage promotion (`ShaderRead=1`, `RenderTarget=4`, `PixelFormatView=16`). -/
structure TextureUsageBits where
  shaderRead : Bool
  renderTarget : Bool
  pixelFormatView : Bool
  deriving DecidableEq, Repr

def TextureUsageBits.toMask (u : TextureUsageBits) : Nat :=
  (if u.shaderRead then 1 else 0) |||
  (if u.renderTarget then 4 else 0) |||
  (if u.pixelFormatView then 16 else 0)

def TextureUsageBits.ofMask (m : Nat) : TextureUsageBits :=
  { shaderRead := (m &&& 1) != 0
  , renderTarget := (m &&& 4) != 0
  , pixelFormatView := (m &&& 16) != 0
  }

/-- Join operation (`cur ⊔ req`) on `TextureUsageBits`. -/
def promoteUsage (cur req : TextureUsageBits) : TextureUsageBits :=
  { shaderRead := cur.shaderRead || req.shaderRead
  , renderTarget := cur.renderTarget || req.renderTarget
  , pixelFormatView := cur.pixelFormatView || req.pixelFormatView
  }

/-- Mask-level form of `promoteUsage` for direct C++23 `constexpr` extraction (`F-BACK-3.1`). -/
def promoteTextureUsageMask (curMask reqMask : Nat) : Nat :=
  (curMask ||| reqMask) &&& 21

/-- Non-monotone replacement (negative control: drops existing capability bits). -/
def buggyReplaceUsage (_cur req : TextureUsageBits) : TextureUsageBits := req

/-- Partial order `a ⊑ b`: every active capability bit in `a` remains active in `b`. -/
def usageLeq (a b : TextureUsageBits) : Prop :=
  (a.shaderRead = true → b.shaderRead = true) ∧
  (a.renderTarget = true → b.renderTarget = true) ∧
  (a.pixelFormatView = true → b.pixelFormatView = true)

/-- RT-vs-SR same-texture feedback loop predicate (`R-BACK-5.14`). -/
def isTextureFeedbackLoop (rtTexId sampledTexId : Nat) (rtBound sampledBound : Bool) : Bool :=
  rtBound && sampledBound && rtTexId != 0 && rtTexId == sampledTexId

-- ============================================================================
-- F-BACK-3.3: Present Acquire & Pacing Policy Total ADT
-- ============================================================================

/-- Matches `core::PresentInterval`: `Immediate = 0`, `Default = 1`, `Two = 2`. -/
inductive AppPresentInterval where
  | immediate
  | defaultOne
  | two
  deriving DecidableEq, Repr

def AppPresentInterval.ofNat? : Nat → Option AppPresentInterval
  | 0 => some .immediate
  | 1 => some .defaultOne
  | 2 => some .two
  | _ => none

/-- Effective present interval matching `resolvePresentPacing` in
    `src/dxmt9/present/dxmt9_present_policy.hpp`. -/
def resolveEffectivePresentInterval (app : AppPresentInterval)
    (overrideInterval : Int) (disableVsync : Bool) : Nat :=
  if disableVsync || overrideInterval == 0 then
    0
  else if overrideInterval ≥ 1 && overrideInterval ≤ 4 then
    overrideInterval.toNat
  else
    match app with
    | .immediate => 0
    | .defaultOne => 1
    | .two => 2

def resolveEffectivePresentIntervalOrd (appIntervalOrd : Nat)
    (overrideInterval : Int) (disableVsync : Bool) : Nat :=
  if disableVsync || overrideInterval == 0 then
    0
  else if overrideInterval ≥ 1 && overrideInterval ≤ 4 then
    overrideInterval.toNat
  else if appIntervalOrd == 0 then
    0
  else if appIntervalOrd == 2 then
    2
  else
    1

inductive PresentPacingModeKind where
  | headless
  | immediateUnlocked
  | displaySynced
  | pacedDuration
  deriving DecidableEq, Repr

structure PresentPacingModeResult where
  kind : PresentPacingModeKind
  effectiveInterval : Nat
  deriving DecidableEq, Repr

def resolvePresentPacingModeOrd (appIntervalOrd : Nat) (overrideInterval : Int)
    (disableVsync layerDisplaySync headless : Bool) : PresentPacingModeResult :=
  if headless then
    { kind := .headless, effectiveInterval := 0 }
  else
    let eff := resolveEffectivePresentIntervalOrd appIntervalOrd overrideInterval disableVsync
    if eff == 0 then
      { kind := .immediateUnlocked, effectiveInterval := 0 }
    else if layerDisplaySync then
      { kind := .displaySynced, effectiveInterval := eff }
    else
      { kind := .pacedDuration, effectiveInterval := eff }

/-- Closed Present pacing ADT (`F-BACK-3.3`). -/
inductive PresentPacingMode where
  | headless
  | immediateUnlocked
  | displaySynced (interval : Nat)
  | pacedDuration (interval : Nat)
  deriving DecidableEq, Repr

def PresentPacingMode.tagNat : PresentPacingMode → Nat
  | .headless => 0
  | .immediateUnlocked => 1
  | .displaySynced _ => 2
  | .pacedDuration _ => 3

def PresentPacingMode.blocksOnVsync : PresentPacingMode → Bool
  | .headless => false
  | .immediateUnlocked => false
  | .displaySynced _ => true
  | .pacedDuration _ => true

def resolvePresentPacingMode (app : AppPresentInterval) (overrideInterval : Int)
    (disableVsync layerDisplaySync headless : Bool) : PresentPacingMode :=
  if headless then
    .headless
  else
    let eff := resolveEffectivePresentInterval app overrideInterval disableVsync
    if eff == 0 then
      .immediateUnlocked
    else if layerDisplaySync then
      .displaySynced eff
    else
      .pacedDuration eff

def kMaxQueuedChunks : Nat := 31

def presentOrdinalBoundaryTarget (presentOrdinal maxFrameLatency : Nat) : Nat :=
  if presentOrdinal == 0 then
    0
  else
    let clamped := max 1 (min maxFrameLatency kMaxQueuedChunks)
    if presentOrdinal ≤ clamped then 0 else presentOrdinal - clamped

/-- ProMotion clock-based present tick scheduler (`presentAtTime`).
    Returns the next host presentation timestamp in nanoseconds while keeping
    lead margin `>= leadMarginNs` ahead of `nowNs` and bounding backlog lag. -/
def advanceClockTickNs (prevTickNs nowNs periodNs leadMarginNs maxBacklogFrames : Nat) : Nat :=
  let earliest := nowNs + leadMarginNs
  if periodNs == 0 then
    earliest
  else if prevTickNs == 0 then
    earliest
  else
    let candidate := prevTickNs + periodNs
    let maxAllowed := earliest + periodNs * max 1 maxBacklogFrames
    if candidate < earliest then
      earliest
    else if candidate > maxAllowed then
      maxAllowed
    else
      candidate

-- ============================================================================
-- F-BACK-3.4: `MTLHeap` Three-Tier Pool Partition & Deferred Reclamation
-- ============================================================================

inductive HeapFamily where
  | privateTexture
  | sharedTextureUm
  | sharedBuffer
  deriving DecidableEq, Repr

def HeapFamily.toNat : HeapFamily → Nat
  | .privateTexture => 0
  | .sharedTextureUm => 1
  | .sharedBuffer => 2

def kHeapEligibilityFootprintBytes : Nat := 65536
def kManagedHeapBufferMaxBytes : Nat := 16384
/-- Matches `dxmt9::core::UsageRenderTarget` (`1u << 1`), `UsageDepthStencil` (`1u << 2`),
    and `UsageDynamic` (`1u << 3`) in `include/dxmt9/core_constants.hpp`. -/
def kUsageRenderTarget : Nat := 0x2
def kUsageDepthStencil : Nat := 0x4
def kUsageDynamic : Nat := 0x8

def usageBlocksHeap (usage : Nat) : Bool :=
  ((usage &&& kUsageRenderTarget) != 0) ||
  ((usage &&& kUsageDepthStencil) != 0) ||
  ((usage &&& kUsageDynamic) != 0)

/-- Matches `HeapManager::classifyTexture` (`pool`: 0=Default, 1=Managed, 2=SystemMem, 3=Scratch). -/
def classifyTextureHeap (footprint pool usage : Nat) : Option HeapFamily :=
  if footprint == 0 || footprint > kHeapEligibilityFootprintBytes || usageBlocksHeap usage then
    none
  else if pool == 0 then
    some .privateTexture
  else if pool == 1 then
    some .sharedTextureUm
  else
    none

def classifyTextureHeapOrd (footprint pool usage : Nat) : Nat :=
  match classifyTextureHeap footprint pool usage with
  | some f => f.toNat
  | none => 0xFF

/-- Matches `HeapManager::classifyBuffer` (`pool`: 0=Default, 1=Managed, 2=SystemMem, 3=Scratch). -/
def classifyBufferHeap (footprint pool usage : Nat) : Option HeapFamily :=
  if footprint == 0 || footprint > kHeapEligibilityFootprintBytes || usageBlocksHeap usage then
    none
  else if pool == 0 then
    some .sharedBuffer
  else if pool == 1 && footprint ≤ kManagedHeapBufferMaxBytes then
    some .sharedBuffer
  else
    none

def classifyBufferHeapOrd (footprint pool usage : Nat) : Nat :=
  match classifyBufferHeap footprint pool usage with
  | some f => f.toNat
  | none => 0xFF

/-- Matches `HeapManager::retireFreedHeaps` (`liveMembers == 0 && lastUsedSeq <= completedSeq`). -/
def heapEligibleForReclaim (liveMembers lastUsedSeq completedSeq : Nat) : Bool :=
  liveMembers == 0 && lastUsedSeq ≤ completedSeq

def buggyHeapReclaimIgnoringWaterline (liveMembers _lastUsedSeq _completedSeq : Nat) : Bool :=
  liveMembers == 0

-- ============================================================================
-- Core-Only Theorems (`F-BACK-3.1`, `3.3`, `3.4`)
-- ============================================================================

/-- Theorem 1 (`F-BACK-3.1`): `promoteUsage` forms a commutative, associative,
    idempotent, monotone join-semilattice over `TextureUsageBits`. -/
theorem promote_usage_join_semilattice (a b c : TextureUsageBits) :
    promoteUsage a b = promoteUsage b a ∧
    promoteUsage (promoteUsage a b) c = promoteUsage a (promoteUsage b c) ∧
    promoteUsage a a = a ∧
    usageLeq a (promoteUsage a b) ∧
    usageLeq b (promoteUsage a b) := by
  cases a with | mk a1 a2 a3 =>
  cases b with | mk b1 b2 b3 =>
  cases c with | mk c1 c2 c3 =>
  cases a1 <;> cases a2 <;> cases a3 <;>
  cases b1 <;> cases b2 <;> cases b3 <;>
  cases c1 <;> cases c2 <;> cases c3 <;>
  simp [promoteUsage, usageLeq]

/-- Theorem 2 (`F-BACK-3.1` negative control): Replacing usage instead of joining
    drops active `ShaderRead` when promoting to `RenderTarget`. -/
theorem buggy_usage_replace_drops_capability_refuted :
    let cur : TextureUsageBits := ⟨true, false, false⟩
    let req : TextureUsageBits := ⟨false, true, false⟩
    (promoteUsage cur req).shaderRead = true ∧
    (buggyReplaceUsage cur req).shaderRead = false := by
  decide

/-- Theorem 3 (`F-BACK-3.1`): Active feedback loop holds iff both RT and SR are bound
    to the exact same non-zero texture handle. -/
theorem feedback_loop_classification_exact (rt sr : Nat) (rtB srB : Bool) :
    isTextureFeedbackLoop rt sr rtB srB = true ↔
      (rtB = true ∧ srB = true ∧ rt ≠ 0 ∧ rt = sr) := by
  unfold isTextureFeedbackLoop
  simp only [Bool.and_eq_true, bne_iff_ne, beq_iff_eq]
  grind

/-- Theorem 4 (`F-BACK-3.3`): `IMMEDIATE` (or `disableVsync` or `overrideInterval = 0`)
    never blocks on VSync, and `headless` always maps to `.headless`. -/
theorem present_immediate_and_headless_never_block_vsync
    (app : AppPresentInterval) (ov : Int) (dv lds hl : Bool) :
    (hl = true → resolvePresentPacingMode app ov dv lds hl = .headless) ∧
    (dv = true → (resolvePresentPacingMode app ov dv lds hl).blocksOnVsync = false) ∧
    (ov = 0 → (resolvePresentPacingMode app ov dv lds hl).blocksOnVsync = false) ∧
    (app = .immediate → ov < 0 → (resolvePresentPacingMode app ov dv lds hl).blocksOnVsync = false) := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · intro h; simp [resolvePresentPacingMode, h]
  · intro h; cases hl <;> simp [resolvePresentPacingMode, resolveEffectivePresentInterval, h, PresentPacingMode.blocksOnVsync]
  · intro h; cases hl <;> simp [resolvePresentPacingMode, resolveEffectivePresentInterval, h, PresentPacingMode.blocksOnVsync]
  · intro ha ho
    cases hl
    · have h2 : (decide (ov ≥ 1) && decide (ov ≤ 4)) = false := by
        have : ¬ (ov ≥ 1) := by omega
        simp [this]
      cases dv <;> simp [resolvePresentPacingMode, resolveEffectivePresentInterval, ha, h2, PresentPacingMode.blocksOnVsync]
    · simp [resolvePresentPacingMode, PresentPacingMode.blocksOnVsync]

/-- Theorem 5 (`F-BACK-3.3`): `presentOrdinalBoundaryTarget` is always `≤ presentOrdinal`
    and bounds the in-flight frame lag by `clamp(maxFrameLatency, 1, 31)`. -/
theorem present_boundary_target_bounded (ord lat : Nat) :
    presentOrdinalBoundaryTarget ord lat ≤ ord ∧
    ord - presentOrdinalBoundaryTarget ord lat ≤ max 1 (min lat kMaxQueuedChunks) := by
  unfold presentOrdinalBoundaryTarget
  dsimp only
  split
  · next h =>
    have ho : ord = 0 := by simpa using h
    subst ho; omega
  · split <;> omega

/-- Theorem 5b (`F-BACK-3.3`): `advanceClockTickNs` always schedules at least
    `leadMarginNs` in the future and never lets backlog exceed
    `periodNs * max 1 maxBacklogFrames`. -/
theorem advance_clock_tick_bounded (prev now period lead maxBacklog : Nat) :
    let next := advanceClockTickNs prev now period lead maxBacklog
    now + lead ≤ next ∧
    next ≤ now + lead + period * max 1 maxBacklog := by
  unfold advanceClockTickNs
  dsimp only
  split
  · omega
  · split
    · omega
    · split
      · omega
      · split <;> omega

/-- Theorem 6 (`F-BACK-3.4`): Texture and buffer heap classifications partition into
    disjoint families and strictly exclude zero/oversize footprints and RT/DS/Dynamic usage. -/
theorem heap_three_tier_partition_and_exclusions (fp pool usage : Nat) :
    classifyTextureHeap fp pool usage ≠ some .sharedBuffer ∧
    classifyBufferHeap fp pool usage ≠ some .privateTexture ∧
    classifyBufferHeap fp pool usage ≠ some .sharedTextureUm ∧
    ((fp = 0 ∨ fp > kHeapEligibilityFootprintBytes ∨ usageBlocksHeap usage = true) →
      classifyTextureHeap fp pool usage = none ∧ classifyBufferHeap fp pool usage = none) := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · unfold classifyTextureHeap
    split
    · decide
    · split
      · decide
      · split <;> decide
  · unfold classifyBufferHeap
    split
    · decide
    · split
      · decide
      · split <;> decide
  · unfold classifyBufferHeap
    split
    · decide
    · split
      · decide
      · split <;> decide
  · intro h
    have hcond : (fp == 0 || decide (fp > kHeapEligibilityFootprintBytes) || usageBlocksHeap usage) = true := by
      rcases h with h0 | hgt | hu
      · simp [h0]
      · simp [hgt]
      · simp [hu]
    simp [classifyTextureHeap, classifyBufferHeap, hcond]

/-- Theorem 7 (`F-BACK-3.4`): Deferred heap reclamation requires both zero live members
    and GPU completion passing `lastUsedSeq`. -/
theorem heap_reclaim_requires_zero_live_and_waterline (live lastSeq compSeq : Nat) :
    heapEligibleForReclaim live lastSeq compSeq = true ↔ (live = 0 ∧ lastSeq ≤ compSeq) := by
  unfold heapEligibleForReclaim
  simp [Bool.and_eq_true]

/-- Theorem 8 (`F-BACK-3.4` negative control): Reclaiming an empty heap without checking
    `lastUsedSeq ≤ completedSeq` permits premature free of in-flight GPU memory. -/
theorem buggy_heap_reclaim_ignoring_waterline_refuted :
    heapEligibleForReclaim 0 5 3 = false ∧
    buggyHeapReclaimIgnoringWaterline 0 5 3 = true := by
  decide

/-- Theorem 9 (`F-BACK-3.4`): Every texture accepted into a heap family has
    `UsageDynamic = 0` and lands in the exact storage-mode family matching
    `toResourceOptions(pool, usage)` (`PrivateTexture` for `Default`,
    `SharedTextureUm` for `Managed`), ruling out cross-storage-mode heap assertions. -/
theorem heap_texture_storage_mode_sound (fp pool usage : Nat) (fam : HeapFamily)
    (h : classifyTextureHeap fp pool usage = some fam) :
    (usage &&& kUsageDynamic) == 0 ∧
    ((pool = 0 ∧ fam = .privateTexture) ∨ (pool = 1 ∧ fam = .sharedTextureUm)) := by
  unfold classifyTextureHeap at h
  split at h
  · cases h
  · next hnot =>
    have hblk : usageBlocksHeap usage = false := by
      revert hnot
      cases h0 : (fp == 0) <;> cases h1 : decide (fp > kHeapEligibilityFootprintBytes) <;>
        cases h2 : usageBlocksHeap usage <;> simp
    have hdyn : (usage &&& kUsageDynamic) == 0 := by
      unfold usageBlocksHeap at hblk
      revert hblk
      cases ((usage &&& kUsageRenderTarget) != 0) <;>
        cases ((usage &&& kUsageDepthStencil) != 0) <;>
        cases h3 : ((usage &&& kUsageDynamic) != 0) <;> simp at *
      exact by simpa [bne_iff_ne] using h3
    split at h
    · next hp0 =>
      injection h with hfam
      exact ⟨hdyn, Or.inl ⟨by simpa using hp0, hfam.symm⟩⟩
    · split at h
      · next hp1 =>
        injection h with hfam
        exact ⟨hdyn, Or.inr ⟨by simpa using hp1, hfam.symm⟩⟩
      · cases h

-- ============================================================================
-- F-BACK-6.1: Decoupled Latest-Frame Async Eligibility & VSync JIT Pacer
-- ============================================================================

/-- Strict eligibility gate for HedgehogWSI-inspired decoupled latest-frame
    async presentation (`R-BACK-6.17`). Only uncapped `ImmediateUnlocked`
    presents without frame caps, clock pacing, headless outputs, Metal capture,
    or mirror reservations may activate the async ring. -/
def asyncPresentEligible (asyncEnabled isImmediate hasFrameLimit hasClockHz
    isHeadless hasCapture hasMirror : Bool) : Bool :=
  asyncEnabled && isImmediate && !hasFrameLimit && !hasClockHz &&
  !isHeadless && !hasCapture && !hasMirror

/-- Theorem 10 (`F-BACK-6.1`): `asyncPresentEligible` never bypasses paced,
    frame-limited, clock-paced, headless, capture, or mirror paths. -/
theorem async_present_never_bypasses_paced
    (asyncEnabled isImmediate hasFrameLimit hasClockHz isHeadless hasCapture hasMirror : Bool)
    (h : asyncPresentEligible asyncEnabled isImmediate hasFrameLimit hasClockHz
           isHeadless hasCapture hasMirror = true) :
    asyncEnabled = true ∧ isImmediate = true ∧ hasFrameLimit = false ∧
    hasClockHz = false ∧ isHeadless = false ∧ hasCapture = false ∧ hasMirror = false := by
  unfold asyncPresentEligible at h
  cases asyncEnabled <;> cases isImmediate <;> cases hasFrameLimit <;>
    cases hasClockHz <;> cases isHeadless <;> cases hasCapture <;> cases hasMirror <;>
    simp at h ⊢

/-- Closed-loop VSync JIT pre-acquire pacer step (`R-BACK-6.18`).
    All timestamps/durations are in nanoseconds; uses saturating Nat subtraction. -/
def stepJitPacerDelayNs (curDelayNs observedBlockNs targetNs incThreshNs
    lowGuardNs maxStepUpNs maxDelayNs : Nat) (isFifo dropped resetFlag : Bool) : Nat :=
  if resetFlag || dropped || !isFifo then
    0
  else if observedBlockNs < lowGuardNs then
    let dropAmt := lowGuardNs - observedBlockNs
    min (curDelayNs - dropAmt * 2) maxDelayNs
  else if observedBlockNs > incThreshNs then
    let delta := min (observedBlockNs - targetNs) maxStepUpNs
    min (curDelayNs + delta) maxDelayNs
  else
    min curDelayNs maxDelayNs

/-- Theorem 11 (`F-BACK-6.1`): JIT pacer output is always bounded by `maxDelayNs`. -/
theorem jit_pacer_delay_bounded
    (cur obs target incThresh lowGuard maxStepUp maxDelay : Nat)
    (isFifo dropped resetFlag : Bool) :
    stepJitPacerDelayNs cur obs target incThresh lowGuard maxStepUp maxDelay
      isFifo dropped resetFlag ≤ maxDelay := by
  unfold stepJitPacerDelayNs
  split
  · omega
  · split
    · exact Nat.min_le_right _ _
    · split
      · exact Nat.min_le_right _ _
      · exact Nat.min_le_right _ _

/-- Theorem 12 (`F-BACK-6.1`): Reset, dropped/occluded frame, or non-FIFO mode
    immediately clears JIT delay to `0`. -/
theorem jit_pacer_reset_or_non_fifo_zero
    (cur obs target incThresh lowGuard maxStepUp maxDelay : Nat)
    (isFifo dropped resetFlag : Bool)
    (h : resetFlag = true ∨ dropped = true ∨ isFifo = false) :
    stepJitPacerDelayNs cur obs target incThresh lowGuard maxStepUp maxDelay
      isFifo dropped resetFlag = 0 := by
  unfold stepJitPacerDelayNs
  have hcond : (resetFlag || dropped || !isFifo) = true := by
    rcases h with hr | hd | hn
    · simp [hr]
    · simp [hd]
    · simp [hn]
  simp [hcond]

/-- Theorem 13 (`F-BACK-6.1`): Single-frame JIT delay increase never exceeds
    `maxStepUpNs` when starting within `maxDelayNs`. -/
theorem jit_pacer_step_up_bounded
    (cur obs target incThresh lowGuard maxStepUp maxDelay : Nat)
    (isFifo dropped resetFlag : Bool) (_hcur : cur ≤ maxDelay) :
    stepJitPacerDelayNs cur obs target incThresh lowGuard maxStepUp maxDelay
      isFifo dropped resetFlag ≤ cur + maxStepUp := by
  unfold stepJitPacerDelayNs
  split
  · omega
  · split
    · refine Nat.le_trans (Nat.min_le_left _ _) ?_; omega
    · split
      · refine Nat.le_trans (Nat.min_le_left _ _) ?_; omega
      · refine Nat.le_trans (Nat.min_le_left _ _) ?_; omega

-- ============================================================================
-- F-BACK-6.4: Half-Refresh JIT Pacing & Dual-Tick Interpolation Cadence
-- ============================================================================

/-- Display period in nanoseconds for a clamped refresh rate (`24..480 Hz`,
    defaulting to `60 Hz` outside range). -/
def halfRefreshDisplayPeriodNs (refreshHz : Nat) : Nat :=
  let safeHz := if refreshHz ≥ 24 && refreshHz ≤ 480 then refreshHz else 60
  1000000000 / safeHz

/-- Producer frame period targeting half the display refresh rate (`2x` display
    period) for 2x frame interpolation (`R-BACK-6.20`). -/
def halfRefreshProducerPeriodNs (refreshHz : Nat) : Nat :=
  2 * halfRefreshDisplayPeriodNs refreshHz

/-- Half-refresh JIT pacer delay combining residual period deficit with the
    closed-loop servo delay, bounded by `maxDelayNs` (`R-BACK-6.20`). -/
def computeHalfRefreshPacerDelayNs (curJitDelayNs frameElapsedNs
    producerPeriodNs maxDelayNs : Nat) (dropped resetFlag : Bool) : Nat :=
  if resetFlag || dropped || producerPeriodNs == 0 then
    0
  else
    let periodDeficit := producerPeriodNs - frameElapsedNs
    min (max periodDeficit curJitDelayNs) maxDelayNs

/-- Target display timestamp for the real frame (`F_n`) emitted one display
    period after the interpolated frame (`F_{n-0.5}`) (`R-BACK-6.20`). -/
def dualTickRealPresentNs (anchorReadyNs displayPeriodNs gpuFgEstNs : Nat) : Nat :=
  anchorReadyNs + gpuFgEstNs + displayPeriodNs

/-- Theorem 14 (`F-BACK-6.4`): Producer period is exactly twice a strictly
    positive display period for every refresh-rate input. -/
theorem half_refresh_periods_exact_double (hz : Nat) :
    halfRefreshProducerPeriodNs hz = 2 * halfRefreshDisplayPeriodNs hz ∧
    halfRefreshDisplayPeriodNs hz > 0 := by
  refine ⟨rfl, ?_⟩
  unfold halfRefreshDisplayPeriodNs
  dsimp only
  split
  · next h =>
    have hle : hz ≤ 480 := by
      simp only [Bool.and_eq_true, decide_eq_true_eq] at h
      exact h.2
    have hpos : 0 < hz := by
      simp only [Bool.and_eq_true, decide_eq_true_eq] at h
      omega
    exact Nat.div_pos (by omega) hpos
  · omega

/-- Theorem 15 (`F-BACK-6.4`): Half-refresh pacer delay never exceeds
    `maxDelayNs`. -/
theorem half_refresh_pacer_delay_bounded
    (cur elapsed prod maxD : Nat) (dropped reset : Bool) :
    computeHalfRefreshPacerDelayNs cur elapsed prod maxD dropped reset ≤ maxD := by
  unfold computeHalfRefreshPacerDelayNs
  split
  · omega
  · exact Nat.min_le_right _ _

/-- Theorem 16 (`F-BACK-6.4`): Reset, dropped frame, or zero producer period
    immediately clears half-refresh delay to `0`. -/
theorem half_refresh_pacer_reset_or_drop_zero
    (cur elapsed prod maxD : Nat) (dropped reset : Bool)
    (h : reset = true ∨ dropped = true ∨ prod = 0) :
    computeHalfRefreshPacerDelayNs cur elapsed prod maxD dropped reset = 0 := by
  unfold computeHalfRefreshPacerDelayNs
  have hcond : (reset || dropped || prod == 0) = true := by
    rcases h with hr | hd | hp
    · simp [hr]
    · simp [hd]
    · simp [hp]
  simp [hcond]

/-- Theorem 17 (`F-BACK-6.4`): When active and within `maxDelayNs`, the
    half-refresh delay honors at least the residual period deficit. -/
theorem half_refresh_pacer_honors_period_deficit
    (cur elapsed prod maxD : Nat)
    (hprod : prod > 0) (hle : prod - elapsed ≤ maxD) :
    prod - elapsed ≤ computeHalfRefreshPacerDelayNs cur elapsed prod maxD false false := by
  unfold computeHalfRefreshPacerDelayNs
  have hcond : (false || false || prod == 0) = false := by
    have : prod ≠ 0 := by omega
    simp [this]
  simp only [hcond, Bool.false_eq_true, ↓reduceIte]
  omega

/-- Theorem 18 (`F-BACK-6.4`): Real frame tick strictly follows the interpolated
    frame tick by exactly one `displayPeriodNs`. -/
theorem dual_tick_cadence_monotone
    (anchorReady displayPeriod gpuFgEst : Nat) (hpos : displayPeriod > 0) :
    anchorReady + gpuFgEst < dualTickRealPresentNs anchorReady displayPeriod gpuFgEst ∧
    dualTickRealPresentNs anchorReady displayPeriod gpuFgEst - (anchorReady + gpuFgEst) =
      displayPeriod := by
  unfold dualTickRealPresentNs
  omega

-- ============================================================================
-- Track 3a: Shared Texture Heap Bypass, Storage-Mode Guard & Lock-Scope Gate
-- ============================================================================

def classifyTextureHeapWithSharedOrd (footprint pool usage : Nat) (isShared : Bool) : Nat :=
  if isShared then 0xFF else classifyTextureHeapOrd footprint pool usage

def heapStorageModeCompatible (familyStorageMode texStorageMode : Nat) : Bool :=
  familyStorageMode == texStorageMode

def preparedDrawBatchDestinationAvailable (stopped arenaActive directActive : Bool) : Bool :=
  !stopped && !arenaActive && !directActive

theorem shared_texture_never_heap_allocated (footprint pool usage : Nat) :
    classifyTextureHeapWithSharedOrd footprint pool usage true = 0xFF := by
  rfl

theorem lock_scope_destination_requires_quiescent_unused_slot (s a d : Bool) :
    preparedDrawBatchDestinationAvailable s a d = true ↔ (s = false ∧ a = false ∧ d = false) := by
  cases s <;> cases a <;> cases d <;> decide

-- ============================================================================
-- Track 5: Memoryless -> Private Promotion & MTLResidencySet Hard Constraints
-- (`src/dxmt9/resources/dxmt9_resource_pool_texture.mm`)
-- ============================================================================

def surfaceEligibleForMemoryless
    (depthAliased tbdrOpts supportsApple3 discardable lockable shared
     isDepthStencil sampleCountGt1 isPrivateStorage : Bool) : Bool :=
  !depthAliased && tbdrOpts && supportsApple3 && discardable && !lockable && !shared &&
  (isDepthStencil || sampleCountGt1) && isPrivateStorage

def surfaceShouldRegisterInResidency (hasTexture isMemoryless : Bool) : Bool :=
  hasTexture && !isMemoryless

def surfaceShouldCreatePrivateSrgbView (supportsSrgbView isMemoryless : Bool) : Bool :=
  supportsSrgbView && !isMemoryless

def surfaceUndefinedAspectMaskOnCreate (tbdrOpts shared depthAliased : Bool) : Nat :=
  if tbdrOpts && !shared && !depthAliased then 7 else 0

def surfacePromoteRetireSeq (retireSeqId lastUsedSeqId : Nat) : Nat :=
  max retireSeqId lastUsedSeqId

theorem memoryless_never_registered_in_residency (hasTex : Bool) :
    surfaceShouldRegisterInResidency hasTex true = false := by
  cases hasTex <;> decide

theorem memoryless_never_creates_texture_view (supportsSrgb : Bool) :
    surfaceShouldCreatePrivateSrgbView supportsSrgb true = false := by
  cases supportsSrgb <;> decide

theorem memoryless_excludes_depth_aliased_shared_lockable
    (tbdr a3 disc ds sc priv : Bool) :
    surfaceEligibleForMemoryless true tbdr a3 disc false false ds sc priv = false ∧
    surfaceEligibleForMemoryless false tbdr a3 disc true false ds sc priv = false ∧
    surfaceEligibleForMemoryless false tbdr a3 disc false true ds sc priv = false := by
  cases tbdr <;> cases a3 <;> cases disc <;> cases ds <;> cases sc <;> cases priv <;> decide

theorem promote_retire_seq_never_precedes_last_use (retireSeq lastUsed : Nat) :
    retireSeq ≤ surfacePromoteRetireSeq retireSeq lastUsed ∧
    lastUsed ≤ surfacePromoteRetireSeq retireSeq lastUsed := by
  unfold surfacePromoteRetireSeq
  exact ⟨Nat.le_max_left _ _, Nat.le_max_right _ _⟩

theorem buggy_register_memoryless_residency_refuted :
    surfaceShouldRegisterInResidency true true = false ∧
    surfaceShouldCreatePrivateSrgbView true true = false := by
  decide

-- ============================================================================
-- Track C (3.9): Present / Async Ring / HUD Policy SSOT
-- (`src/dxmt9/present/dxmt9_presenter.mm`, `src/dxmt9/present/dxmt9_hud.mm`)
-- ============================================================================

def resolvePresentHdrActive (hdrCfg isOffscreen supportsEdr : Bool) : Bool :=
  hdrCfg && !isOffscreen && supportsEdr

/-- `115 = PixelFormat::RGBA16Float`, `80 = PixelFormat::BGRA8Unorm`. -/
def resolvePresentLayerPixelFormat (hdrActive : Bool) : Nat :=
  if hdrActive then 115 else 80

def resolvePresentLayerFramebufferOnly (forceNonFbOnly envFbOnly : Bool) : Bool :=
  if forceNonFbOnly then false else envFbOnly

def clampPresentMaxDrawableCount (requested : Nat) : Nat :=
  max 1 (min requested 3)

def resolvePresentTargetDim (drawableDim fallbackDim : Nat) : Nat :=
  if drawableDim > 0 then drawableDim else max 1 fallbackDim

def resolvePresentSdrPipelineIdx (opaqueAlpha applyGamma : Bool) : Nat :=
  (if applyGamma then 2 else 0) + (if opaqueAlpha then 1 else 0)

def resolvePresentHdrPipelineIdx (opaqueAlpha sourceIsFloat applyGamma : Bool) : Nat :=
  (if applyGamma then 4 else 0) + (if sourceIsFloat then 2 else 0) + (if opaqueAlpha then 1 else 0)

def presentBlitFastPathEligible
    (allowBlit hasOutput useAsyncRing hdrActive fbOnly applyGamma opaqueAlpha hasSrc hasDst : Bool)
    (srcW srcH dstW dstH srcFmt dstFmt : Nat) : Bool :=
  let targetFbOnly := if useAsyncRing then false else fbOnly
  allowBlit && !hasOutput && !hdrActive && !targetFbOnly && !applyGamma &&
  !opaqueAlpha && hasSrc && hasDst &&
  srcW == dstW && srcH == dstH && srcFmt == dstFmt

def shouldSplitPresentCommandBuffer (hasActiveSceneWork canCoalescePresent : Bool) : Bool :=
  hasActiveSceneWork && !canCoalescePresent

def workerGpuInFlightPresentTarget (presentOrdinal maxGpuInFlight : Nat) : Nat :=
  if presentOrdinal == 0 || maxGpuInFlight == 0 || presentOrdinal ≤ maxGpuInFlight then 0
  else presentOrdinal - maxGpuInFlight

def asyncPresentRingNeedsRealloc
    (curW curH curFmt reqW reqH reqFmt : Nat) (hasSlot0 : Bool) : Bool :=
  curW != reqW || curH != reqH || curFmt != reqFmt || !hasSlot0

def asyncPresentSlotBlitCompatible
    (hasSrc hasDst hasQueue : Bool) (srcW srcH srcFmt dstW dstH dstFmt : Nat) : Bool :=
  hasSrc && hasDst && hasQueue && srcW == dstW && srcH == dstH && srcFmt == dstFmt

def resolvePresentLayerDisplaySync
    (pacingDisplaySync asyncEligible isOffscreen asyncDisplaySync : Bool) : Bool :=
  pacingDisplaySync || (asyncEligible && !isOffscreen && asyncDisplaySync)

def hudActualFpsCenti (frames elapsedNs : Nat) : Nat :=
  if elapsedNs == 0 || elapsedNs > 3600000000000 then 0
  else
    let safeFrames := min frames 10000000
    (safeFrames * 100000000000 + elapsedNs / 2) / elapsedNs

def computeAsyncPresentTargetVsyncNs
    (nowNs lastPresentedNs lastScheduledVsyncNs periodNs : Nat) : Nat :=
  if periodNs == 0 then 0
  else
    let anchor := if lastPresentedNs > 0 then lastPresentedNs else lastScheduledVsyncNs
    if anchor == 0 then 0
    else
      let minAfterScheduled :=
        if lastScheduledVsyncNs > 0 then lastScheduledVsyncNs + periodNs / 2 else 0
      let floorNs := max nowNs minAfterScheduled
      if floorNs < anchor then
        anchor
      else
        let steps := (floorNs - anchor) / periodNs + 1
        anchor + steps * periodNs

def computeAsyncPresentSleepNs
    (nowNs targetVsyncNs leadNs periodNs : Nat) : Nat :=
  if periodNs == 0 || targetVsyncNs == 0 || targetVsyncNs ≤ leadNs then 0
  else
    let deadlineNs := targetVsyncNs - leadNs
    if deadlineNs ≤ nowNs then 0
    else min (deadlineNs - nowNs) periodNs

def stepAsyncPresentLeadNs
    (curLeadNs emaBlitNs periodNs : Nat) (missedDeadline : Bool) : Nat :=
  if periodNs == 0 then 0
  else
    let minLead := min 5000000 (periodNs / 3)
    let maxLead := max minLead ((periodNs * 3) / 4)
    let safetyMargin := min 3500000 (periodNs / 4)
    let blitFloor := min maxLead (max minLead (emaBlitNs + safetyMargin))
    let baseCur := if curLeadNs == 0 then blitFloor else curLeadNs
    let nextRaw :=
      if missedDeadline then
        baseCur + min 2000000 (periodNs / 8)
      else if baseCur > blitFloor then
        max blitFloor (baseCur - 50000)
      else
        blitFloor
    min maxLead (max minLead nextRaw)

def refineAsyncPresentPeriodNs
    (curPeriodNs nomPeriodNs observedDeltaNs : Nat) : Nat :=
  if nomPeriodNs == 0 then 0
  else
    let base := if curPeriodNs == 0 then nomPeriodNs else curPeriodNs
    let lowBound := (nomPeriodNs * 3) / 4
    let highBound := (nomPeriodNs * 27) / 20
    if observedDeltaNs ≥ lowBound && observedDeltaNs ≤ highBound then
      (base * 7 + observedDeltaNs) / 8
    else
      base

def detectAsyncPresentDeadlineMiss
    (hadAnchor : Bool) (presentedTimeNs targetVsyncNs presentedDeltaNs periodNs : Nat) : Bool :=
  if !hadAnchor || periodNs == 0 || targetVsyncNs == 0 then false
  else
    presentedTimeNs > targetVsyncNs + periodNs / 2 &&
    presentedDeltaNs > (periodNs * 3) / 2

def shouldRefreshHudNs (nowNs lastRefreshNs minIntervalNs : Nat) : Bool :=
  if lastRefreshNs == 0 then true
  else nowNs ≥ lastRefreshNs && (nowNs - lastRefreshNs) ≥ minIntervalNs

def hudSaturatingDelta (curr prev : Nat) : Nat :=
  if curr ≥ prev then curr - prev else 0

def hudAvgDivisor (frames : Nat) : Nat :=
  if frames > 0 then frames else 1

def hudShouldActivate (hudEnabled mtlHudEnv : Bool) : Bool :=
  hudEnabled && mtlHudEnv

theorem present_hdr_disabled_when_offscreen_or_no_edr (hdrCfg isOff edr : Bool) :
    resolvePresentHdrActive hdrCfg true edr = false ∧
    resolvePresentHdrActive hdrCfg isOff false = false := by
  cases hdrCfg <;> cases isOff <;> cases edr <;> decide

theorem present_max_drawable_count_in_1_3 (req : Nat) :
    1 ≤ clampPresentMaxDrawableCount req ∧ clampPresentMaxDrawableCount req ≤ 3 := by
  unfold clampPresentMaxDrawableCount
  omega

theorem present_target_dim_always_positive (drw fb : Nat) :
    0 < resolvePresentTargetDim drw fb := by
  unfold resolvePresentTargetDim
  split <;> omega

theorem present_pipeline_indices_in_bounds (opA srcF gam : Bool) :
    resolvePresentSdrPipelineIdx opA gam < 4 ∧
    resolvePresentHdrPipelineIdx opA srcF gam < 8 := by
  cases opA <;> cases srcF <;> cases gam <;> decide

theorem present_blit_fast_path_requires_sdr_untransformed_exact_match
    (allowBlit hasOut useAsync hdr fbOnly gam opA hasSrc hasDst : Bool)
    (srcW srcH dstW dstH srcFmt dstFmt : Nat)
    (h : presentBlitFastPathEligible allowBlit hasOut useAsync hdr fbOnly gam opA
           hasSrc hasDst srcW srcH dstW dstH srcFmt dstFmt = true) :
    allowBlit = true ∧ hasOut = false ∧ (useAsync = true ∨ fbOnly = false) ∧ hdr = false ∧
    gam = false ∧ opA = false ∧ hasSrc = true ∧ hasDst = true ∧
    srcW = dstW ∧ srcH = dstH ∧ srcFmt = dstFmt := by
  unfold presentBlitFastPathEligible at h
  simp only [Bool.and_eq_true, Bool.not_eq_true', beq_iff_eq] at h
  rcases h with ⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨h1, h2⟩, h3⟩, h4⟩, h5⟩, h6⟩, h7⟩, h8⟩, h9⟩, h10⟩, h11⟩
  have hfb : useAsync = true ∨ fbOnly = false := by
    cases useAsync
    · simp at h4
      exact Or.inr h4
    · exact Or.inl rfl
  exact ⟨h1, h2, hfb, h3, h5, h6, h7, h8, h9, h10, h11⟩

theorem present_cb_split_mandatory_for_sync_scene_work
    (hasScene canCoalesce : Bool) :
    shouldSplitPresentCommandBuffer true false = true ∧
    shouldSplitPresentCommandBuffer hasScene true = false ∧
    shouldSplitPresentCommandBuffer false canCoalesce = false := by
  cases hasScene <;> cases canCoalesce <;> decide

theorem worker_gpu_in_flight_target_strictly_below_ordinal
    (presentOrdinal maxGpuInFlight : Nat) :
    (presentOrdinal > 0 →
      workerGpuInFlightPresentTarget presentOrdinal maxGpuInFlight < presentOrdinal) ∧
    (maxGpuInFlight > 0 →
      presentOrdinal - workerGpuInFlightPresentTarget presentOrdinal maxGpuInFlight ≤
        maxGpuInFlight) := by
  unfold workerGpuInFlightPresentTarget
  split <;> simp_all [Bool.or_eq_true, beq_iff_eq] <;> omega

theorem async_present_blit_allows_private_slot_when_fbonly :
    presentBlitFastPathEligible true false true false true false false true true
      1280 720 1280 720 80 80 = true := by
  decide

theorem buggy_sync_present_blit_ignores_fbonly_refuted :
    presentBlitFastPathEligible true false false false true false false true true
      1280 720 1280 720 80 80 = false := by
  decide

theorem hud_avg_divisor_always_positive (frames : Nat) :
    0 < hudAvgDivisor frames := by
  unfold hudAvgDivisor
  split <;> omega

theorem hud_saturating_delta_zero_on_underflow (curr prev : Nat) (h : curr < prev) :
    hudSaturatingDelta curr prev = 0 := by
  unfold hudSaturatingDelta
  have hnot : ¬(curr ≥ prev) := by omega
  simp [hnot]

theorem buggy_present_blit_ignores_hdr_refuted :
    presentBlitFastPathEligible true false false true false false false true true
      1280 720 1280 720 80 80 = false := by
  decide

theorem buggy_hud_div_zero_refuted :
    hudAvgDivisor 0 = 1 ∧ hudAvgDivisor 0 ≠ 0 := by
  decide

theorem present_layer_display_sync_preserves_sync_and_offscreen
    (p a o d : Bool) :
    resolvePresentLayerDisplaySync true a o d = true ∧
    resolvePresentLayerDisplaySync p a true d = p ∧
    resolvePresentLayerDisplaySync p false o d = p := by
  cases p <;> cases a <;> cases o <;> cases d <;> decide

theorem present_layer_display_sync_async_matches_policy (d : Bool) :
    resolvePresentLayerDisplaySync false true false d = d := by
  cases d <;> decide

theorem buggy_async_display_sync_leaks_to_sync_refuted :
    resolvePresentLayerDisplaySync false false false true = false := by
  decide

theorem hud_actual_fps_centi_zero_on_zero_or_overflow_elapsed
    (frames elapsedNs : Nat) :
    hudActualFpsCenti frames 0 = 0 ∧
    hudActualFpsCenti 0 elapsedNs = 0 ∧
    (elapsedNs > 3600000000000 → hudActualFpsCenti frames elapsedNs = 0) := by
  refine ⟨?_, ?_, ?_⟩
  · simp [hudActualFpsCenti]
  · unfold hudActualFpsCenti
    split
    · rfl
    · next hnot =>
      have hne : elapsedNs ≠ 0 := by
        intro h0; exact hnot (by simp [h0])
      simp only [Nat.min_eq_left (Nat.zero_le _), Nat.zero_mul, Nat.zero_add]
      exact Nat.div_eq_of_lt (by omega)
  · intro h
    unfold hudActualFpsCenti
    have hcond : (elapsedNs == 0 || decide (elapsedNs > 3600000000000)) = true := by
      simp [h]
    simp [hcond]

theorem hud_actual_fps_centi_60fps_exact :
    hudActualFpsCenti 18 300000000 = 6000 ∧
    hudActualFpsCenti 25 300000000 = 8333 := by
  decide

theorem async_present_target_strictly_after_floor_when_anchored
    (nowNs lastPresentedNs lastScheduledVsyncNs periodNs : Nat)
    (hperiod : periodNs > 0)
    (hanchor : lastPresentedNs > 0 ∨ lastScheduledVsyncNs > 0) :
    nowNs < computeAsyncPresentTargetVsyncNs nowNs lastPresentedNs lastScheduledVsyncNs periodNs ∧
    (lastScheduledVsyncNs > 0 →
      lastScheduledVsyncNs + periodNs / 2 <
        computeAsyncPresentTargetVsyncNs nowNs lastPresentedNs lastScheduledVsyncNs periodNs) := by
  unfold computeAsyncPresentTargetVsyncNs
  have hpeq : (periodNs == 0) = false := by
    have : periodNs ≠ 0 := by omega
    simp [this]
  simp only [hpeq, Bool.false_eq_true, ↓reduceIte]
  let anchor := if lastPresentedNs > 0 then lastPresentedNs else lastScheduledVsyncNs
  have hanchPos : anchor > 0 := by
    by_cases hp : lastPresentedNs > 0
    · change (if lastPresentedNs > 0 then lastPresentedNs else lastScheduledVsyncNs) > 0
      simp [hp]
    · change (if lastPresentedNs > 0 then lastPresentedNs else lastScheduledVsyncNs) > 0
      simp [hp]; rcases hanchor with h1 | h2
      · omega
      · exact h2
  have hanq : (anchor == 0) = false := by
    have : anchor ≠ 0 := by omega
    simp [this]
  simp only [anchor, hanq, Bool.false_eq_true, ↓reduceIte]
  let minAfterScheduled :=
    if lastScheduledVsyncNs > 0 then lastScheduledVsyncNs + periodNs / 2 else 0
  let floorNs := max nowNs minAfterScheduled
  have hgt : floorNs < (if floorNs < anchor then anchor
      else anchor + ((floorNs - anchor) / periodNs + 1) * periodNs) := by
    split
    · assumption
    · next hnot =>
      have hge : anchor ≤ floorNs := by omega
      have hrem : (floorNs - anchor) < ((floorNs - anchor) / periodNs + 1) * periodNs := by
        have hdm := Nat.div_add_mod (floorNs - anchor) periodNs
        have hmlt := Nat.mod_lt (floorNs - anchor) hperiod
        rw [Nat.add_mul, Nat.one_mul, Nat.mul_comm]
        omega
      omega
  dsimp only [floorNs, anchor, minAfterScheduled] at hgt
  refine ⟨by omega, ?_⟩
  intro hs
  have hm : (if lastScheduledVsyncNs > 0 then lastScheduledVsyncNs + periodNs / 2 else 0) =
      lastScheduledVsyncNs + periodNs / 2 := by simp [hs]
  omega

theorem async_present_sleep_bounded_by_period
    (nowNs targetVsyncNs leadNs periodNs : Nat) :
    computeAsyncPresentSleepNs nowNs targetVsyncNs leadNs periodNs ≤ periodNs ∧
    computeAsyncPresentSleepNs nowNs 0 leadNs periodNs = 0 := by
  refine ⟨?_, ?_⟩
  · unfold computeAsyncPresentSleepNs
    split
    · omega
    · dsimp only
      split
      · omega
      · exact Nat.min_le_right _ _
  · simp [computeAsyncPresentSleepNs]

theorem async_present_lead_within_bounds
    (curLeadNs emaBlitNs periodNs : Nat) (missedDeadline : Bool)
    (hperiod : periodNs > 0) :
    let minLead := min 5000000 (periodNs / 3)
    let maxLead := max minLead ((periodNs * 3) / 4)
    minLead ≤ stepAsyncPresentLeadNs curLeadNs emaBlitNs periodNs missedDeadline ∧
    stepAsyncPresentLeadNs curLeadNs emaBlitNs periodNs missedDeadline ≤ maxLead := by
  unfold stepAsyncPresentLeadNs
  have hpeq : (periodNs == 0) = false := by
    have : periodNs ≠ 0 := by omega
    simp [this]
  simp only [hpeq, Bool.false_eq_true, ↓reduceIte]
  omega

theorem async_present_period_refine_rejects_outliers
    (curPeriodNs nomPeriodNs observedDeltaNs : Nat)
    (hnom : nomPeriodNs > 0)
    (hout : observedDeltaNs > (nomPeriodNs * 27) / 20) :
    refineAsyncPresentPeriodNs curPeriodNs nomPeriodNs observedDeltaNs =
      (if curPeriodNs == 0 then nomPeriodNs else curPeriodNs) := by
  unfold refineAsyncPresentPeriodNs
  have hneq : (nomPeriodNs == 0) = false := by
    have : nomPeriodNs ≠ 0 := by omega
    simp [this]
  have hcond : (decide (observedDeltaNs ≥ (nomPeriodNs * 3) / 4) &&
      decide (observedDeltaNs ≤ (nomPeriodNs * 27) / 20)) = false := by
    have hnotle : ¬(observedDeltaNs ≤ (nomPeriodNs * 27) / 20) := by omega
    simp [hnotle]
  simp [hneq, hcond]

theorem buggy_async_sleep_unbounded_refuted :
    computeAsyncPresentSleepNs 100 1000000000 3000000 16666666 ≤ 16666666 := by
  decide

theorem async_present_deadline_miss_false_without_anchor_or_period
    (ha : Bool) (pt tgt delta period : Nat) :
    detectAsyncPresentDeadlineMiss false pt tgt delta period = false ∧
    detectAsyncPresentDeadlineMiss ha pt tgt delta 0 = false ∧
    detectAsyncPresentDeadlineMiss ha pt 0 delta period = false := by
  refine ⟨?_, ?_, ?_⟩
  · simp [detectAsyncPresentDeadlineMiss]
  · simp [detectAsyncPresentDeadlineMiss]
  · simp [detectAsyncPresentDeadlineMiss]

theorem async_present_steady_composited_cadence_not_deadline_miss
    (hadAnchor : Bool) (pt tgt delta period : Nat)
    (hdelta : delta ≤ (period * 3) / 2) :
    detectAsyncPresentDeadlineMiss hadAnchor pt tgt delta period = false := by
  unfold detectAsyncPresentDeadlineMiss
  split
  · rfl
  · have hnot : ¬(delta > (period * 3) / 2) := by omega
    simp [hnot]

theorem async_present_deadline_miss_detects_skipped_late_vsync
    (pt tgt delta period : Nat)
    (hperiod : period > 0) (htgt : tgt > 0)
    (hlate : pt > tgt + period / 2) (hskip : delta > (period * 3) / 2) :
    detectAsyncPresentDeadlineMiss true pt tgt delta period = true := by
  unfold detectAsyncPresentDeadlineMiss
  have hpeq : (period == 0) = false := by
    have : period ≠ 0 := by omega
    simp [this]
  have hteq : (tgt == 0) = false := by
    have : tgt ≠ 0 := by omega
    simp [this]
  simp [hpeq, hteq, hlate, hskip]

theorem buggy_composited_steady_frame_not_missed_refuted :
    detectAsyncPresentDeadlineMiss true 1033333332 1016666666 16666666 16666666 = false ∧
    detectAsyncPresentDeadlineMiss true 2016666666 2008333333 8333333 8333333 = false ∧
    detectAsyncPresentDeadlineMiss true 1033333332 1016666666 33333332 16666666 = true := by
  decide

end Dxmt9Semantics.TexturePolicyPresent
