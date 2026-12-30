import Dxmt9Semantics.Rat

/-!
# Tracing Non-Interference, Clock/Causality, Retention & Fail-Closed `HRESULT` Codec (`F-TRACE-1.1`–`1.3`, `F-CORE-4.2`)

Formal-First models and proofs for:
- `F-TRACE-1.1`: Tracing observer non-interference — enabling, disabling, sealing,
  or dropping trace records NEVER alters any engine state transition, command order,
  sequence-ID waterline, or query readiness outcome.
- `F-TRACE-1.2`: Order-preserving rational clock calibration (`t1 ≤ t2 → mapClock t1 ≤ mapClock t2`)
  over non-negative scale factors and fail-closed causal partial-order bracket check.
- `F-TRACE-1.3`: Referenced evidence retention conservation (`canEvict` requires
  `refCount == 0 ∧ !liveOwner`) and archive-then-restore exact digest identity.
- `F-CORE-4.2`: Lossless, fail-closed PE↔Unix `HRESULT` codec (`toHresult` /
  `fromRawBridgeStatus`) proving round-trip identity on all 12 D3D9/COM status codes,
  zero silent swallowing of error/unknown codes to `D3D_OK`, and fail-closed state/out-ptr
  preservation on failure.
-/

namespace Dxmt9Semantics.TracingHresult

open RatQ

-- ============================================================================
-- F-TRACE-1.1: Tracing Observer Non-Interference
-- ============================================================================

structure ObserverState where
  enabled : Bool
  sealed : Bool
  capacity : Nat
  emitted : Nat
  dropped : Nat
  deriving DecidableEq, Repr

def stepObserver (obs : ObserverState) : ObserverState :=
  if !obs.enabled || obs.sealed then
    obs
  else if obs.emitted < obs.capacity then
    { obs with emitted := obs.emitted + 1 }
  else
    { obs with dropped := obs.dropped + 1 }

def stepObserved {E Ev : Type} (stepEngine : E → Ev → E)
    (st : E × ObserverState) (ev : Ev) : E × ObserverState :=
  (stepEngine st.1 ev, stepObserver st.2)

def runObserved {E Ev : Type} (stepEngine : E → Ev → E)
    (init : E × ObserverState) (evs : List Ev) : E × ObserverState :=
  evs.foldl (stepObserved stepEngine) init

-- ============================================================================
-- F-TRACE-1.2: Rational Clock Calibration & Causal Partial-Order Monotonicity
-- ============================================================================

structure ClockCalibration where
  scaleNum : Nat
  scaleDen : Nat
  scaleDenPos : 0 < scaleDen
  offsetNs : Int

def mapClock (cal : ClockCalibration) (t : RatQ) : RatQ :=
  RatQ.add (RatQ.ofInt cal.offsetNs)
    (RatQ.mul t ⟨(cal.scaleNum : Int), cal.scaleDen, cal.scaleDenPos⟩)

def checkCausalBracket (tsA tsB bracketUncertainty : Int) : Bool :=
  tsA ≤ tsB + bracketUncertainty

-- ============================================================================
-- F-TRACE-1.3: Referenced Evidence Retention Conservation
-- ============================================================================

structure ArtifactRecord where
  digest : Nat
  refCount : Nat
  liveOwner : Bool
  archived : Bool
  deriving DecidableEq, Repr

def canEvictArtifact (a : ArtifactRecord) : Bool :=
  a.refCount == 0 && !a.liveOwner

def canEvictTraceArtifact (refCount : Nat) (liveOwner : Bool) : Bool :=
  canEvictArtifact { digest := 0, refCount := refCount, liveOwner := liveOwner, archived := false }

def buggyCanEvictIgnoringRefs (a : ArtifactRecord) : Bool :=
  !a.liveOwner

def archiveArtifact (a : ArtifactRecord) : ArtifactRecord :=
  { a with archived := true }

def restoreArtifact (a : ArtifactRecord) : ArtifactRecord :=
  { a with archived := false }

-- ============================================================================
-- F-CORE-4.2: Lossless Fail-Closed PE↔Unix `HRESULT` Codec
-- ============================================================================

inductive Dxmt9Status where
  | ok
  | falsePending
  | presentOccluded
  | invalidCall
  | notAvailable
  | deviceLost
  | deviceNotReset
  | notFound
  | outOfVideoMemory
  | outOfMemory
  | notImpl
  | genericFail
  deriving DecidableEq, Repr

def Dxmt9Status.toNat : Dxmt9Status → Nat
  | .ok => 0
  | .falsePending => 1
  | .presentOccluded => 2
  | .invalidCall => 3
  | .notAvailable => 4
  | .deviceLost => 5
  | .deviceNotReset => 6
  | .notFound => 7
  | .outOfVideoMemory => 8
  | .outOfMemory => 9
  | .notImpl => 10
  | .genericFail => 11

/-- Exact Win32 `HRESULT` unsigned 32-bit representation matching `include/dxmt9/core_constants.hpp`. -/
def statusToHresult : Dxmt9Status → Nat
  | .ok => 0x00000000
  | .falsePending => 0x00000001
  | .presentOccluded => 0x08760878
  | .invalidCall => 0x8876086C
  | .notAvailable => 0x8876086A
  | .deviceLost => 0x88760868
  | .deviceNotReset => 0x88760869
  | .notFound => 0x88760866
  | .outOfVideoMemory => 0x8876017C
  | .outOfMemory => 0x8007000E
  | .notImpl => 0x80004001
  | .genericFail => 0x80004005

def hresultSucceeded (hr : Nat) : Bool :=
  (hr &&& 0x80000000) == 0

/-- Fail-closed decoder from raw wire `HRESULT`: known codes map losslessly;
    any unknown/corrupted code maps strictly to `.genericFail` (`E_FAIL = 0x80004005`),
    NEVER to `.ok` (`D3D_OK`). -/
def decodeBridgeHresult (rawHr : Nat) : Dxmt9Status :=
  if rawHr == 0x00000000 then .ok
  else if rawHr == 0x00000001 then .falsePending
  else if rawHr == 0x08760878 then .presentOccluded
  else if rawHr == 0x8876086C then .invalidCall
  else if rawHr == 0x8876086A then .notAvailable
  else if rawHr == 0x88760868 then .deviceLost
  else if rawHr == 0x88760869 then .deviceNotReset
  else if rawHr == 0x88760866 then .notFound
  else if rawHr == 0x8876017C then .outOfVideoMemory
  else if rawHr == 0x8007000E then .outOfMemory
  else if rawHr == 0x80004001 then .notImpl
  else .genericFail

/-- Negative control: buggy decoder defaulting unknown raw codes to `D3D_OK` (`0`). -/
def buggyDecodeBridgeHresultDefaultOk (rawHr : Nat) : Dxmt9Status :=
  if rawHr == 0x8876086C then .invalidCall else .ok

/-- Fail-closed API wrapper: commits `(nextState, nextOut)` iff `SUCCEEDED(hr)`,
    leaving `(curState, curOut)` untouched on any error. -/
def applyFallibleApiCall {S : Type} (curState : S) (curOut : Nat)
    (hr : Nat) (nextState : S) (nextOut : Nat) : S × Nat :=
  if hresultSucceeded hr then (nextState, nextOut) else (curState, curOut)

-- ============================================================================
-- Core-Only Theorems (`F-TRACE-1.1`–`1.3`, `F-CORE-4.2`)
-- ============================================================================

/-- Theorem 1 (`F-TRACE-1.1`): Tracing observer non-interference — for ANY engine
    step function, ANY two observer configurations (enabled/disabled/sealed/full),
    and ANY event stream `evs`, the engine state projection is identical to running
    without the observer. -/
theorem tracing_observer_non_interference {E Ev : Type}
    (stepEngine : E → Ev → E) (e0 : E) (obs1 obs2 : ObserverState) (evs : List Ev) :
    (runObserved stepEngine (e0, obs1) evs).1 = evs.foldl stepEngine e0 ∧
    (runObserved stepEngine (e0, obs1) evs).1 = (runObserved stepEngine (e0, obs2) evs).1 := by
  have hAux : ∀ (e : E) (obs : ObserverState) (xs : List Ev),
      (runObserved stepEngine (e, obs) xs).1 = xs.foldl stepEngine e := by
    intro e obs xs
    induction xs generalizing e obs with
    | nil => rfl
    | cons ev rest ih =>
      simp only [runObserved, List.foldl_cons, stepObserved]
      exact ih (stepEngine e ev) (stepObserver obs)
  exact ⟨hAux e0 obs1 evs, by rw [hAux e0 obs1 evs, hAux e0 obs2 evs]⟩

/-- Theorem 2 (`F-TRACE-1.2`): Rational clock calibration with non-negative scale
    factor is order-preserving (`t1 ≤ t2 → mapClock cal t1 ≤ mapClock cal t2`). -/
theorem rational_clock_calibration_monotone (cal : ClockCalibration) (t1 t2 : RatQ)
    (hle : RatQ.le t1 t2) :
    RatQ.le (mapClock cal t1) (mapClock cal t2) := by
  unfold RatQ.le at hle ⊢
  dsimp [mapClock, RatQ.add, RatQ.mul, RatQ.ofInt]
  have hd : 0 < (cal.scaleDen : Int) := by have := cal.scaleDenPos; omega
  have hs : 0 ≤ (cal.scaleNum : Int) := Int.natCast_nonneg cal.scaleNum
  have h1 : t1.num * (t2.den : Int) * ((cal.scaleNum : Int) * (cal.scaleDen : Int)) ≤
      t2.num * (t1.den : Int) * ((cal.scaleNum : Int) * (cal.scaleDen : Int)) :=
    Int.mul_le_mul_of_nonneg_right hle (Int.mul_nonneg hs (Int.le_of_lt hd))
  push_cast
  grind

/-- Theorem 3 (`F-TRACE-1.2`): Causal bracket check accepts every non-decreasing pair
    under non-negative uncertainty and rejects any inversion exceeding the bracket. -/
theorem causal_bracket_accepts_monotone_and_rejects_inversion (a b unc : Int) :
    (0 ≤ unc → a ≤ b → checkCausalBracket a b unc = true) ∧
    (a > b + unc → checkCausalBracket a b unc = false) := by
  unfold checkCausalBracket
  constructor
  · intro hu hab; simp only [decide_eq_true_eq]; omega
  · intro hgt; simp only [decide_eq_false_iff_not]; omega

/-- Theorem 4 (`F-TRACE-1.3`): Retention eviction NEVER deletes referenced (`refCount > 0`)
    or live-owner artifacts, and archive-then-restore preserves exact content-digest identity. -/
theorem retention_eviction_conserves_referenced_and_digest (a : ArtifactRecord) :
    (canEvictArtifact a = true → a.refCount = 0 ∧ a.liveOwner = false) ∧
    (restoreArtifact (archiveArtifact a)).digest = a.digest := by
  constructor
  · intro h
    unfold canEvictArtifact at h
    simp only [Bool.and_eq_true, beq_iff_eq, Bool.not_eq_true'] at h
    exact h
  · rfl

/-- Theorem 5 (`F-TRACE-1.3` negative control): Evicting based solely on `!liveOwner`
    wrongly deletes a still-referenced artifact (`refCount = 1`). -/
theorem buggy_eviction_ignoring_refcount_refuted :
    let a : ArtifactRecord := ⟨0xABCD, 1, false, false⟩
    canEvictArtifact a = false ∧ buggyCanEvictIgnoringRefs a = true := by
  decide

/-- Theorem 6 (`F-CORE-4.2`): Lossless round-trip across all 12 D3D9/COM `Dxmt9Status`
    codes, every error code maps to `!hresultSucceeded`, and unknown raw wire codes
    fail closed to `E_FAIL` (`!hresultSucceeded`). -/
theorem hresult_codec_roundtrip_and_fail_closed (s : Dxmt9Status) (raw : Nat) :
    decodeBridgeHresult (statusToHresult s) = s ∧
    (s ≠ .ok → s ≠ .falsePending → s ≠ .presentOccluded →
      hresultSucceeded (statusToHresult s) = false) ∧
    (raw ≠ 0x00000000 → raw ≠ 0x00000001 → raw ≠ 0x08760878 →
      hresultSucceeded (statusToHresult (decodeBridgeHresult raw)) = false) := by
  refine ⟨?_, ?_, ?_⟩
  · cases s <;> decide
  · intro h1 h2 h3
    cases s <;> first | exact absurd rfl h1 | exact absurd rfl h2 | exact absurd rfl h3 | decide
  · intro h1 h2 h3
    unfold decodeBridgeHresult
    have b1 : (raw == 0x00000000) = false := by simp [h1]
    have b2 : (raw == 0x00000001) = false := by simp [h2]
    have b3 : (raw == 0x08760878) = false := by simp [h3]
    simp only [b1, b2, b3, Bool.false_eq_true, ↓reduceIte]
    repeat (split; · decide)
    decide

-- ============================================================================
-- F-TRACE-2.1: Trigger Hysteresis, Cooldown, Budget & Non-Interference
-- ============================================================================

def triggerRefreshBudgetNs (refreshHz : Nat) : Nat :=
  1000000000 / (if refreshHz == 0 then 60 else refreshHz)

def triggerCompareValue (observed threshold modeCode : Nat) : Bool :=
  if modeCode == 0 || modeCode == 2 || modeCode == 4 then
    observed > threshold
  else if modeCode == 1 || modeCode == 3 then
    observed >= threshold
  else
    false

def triggerCanFireNow (fires maxFires nowNs lastFireNs cooldownMs : Nat) : Bool :=
  fires < maxFires &&
    (fires == 0 || cooldownMs == 0 ||
      (nowNs >= lastFireNs && nowNs - lastFireNs >= cooldownMs * 1000000))

def triggerNextStreak (matched : Bool) (prevStreak : Nat) : Nat :=
  if matched then
    if prevStreak < 0xFFFFFFFF then prevStreak + 1 else prevStreak
  else
    0

def triggerShouldFireOnStreak (nextStreak consecutiveFrames : Nat) : Bool :=
  nextStreak >= (if consecutiveFrames == 0 then 1 else consecutiveFrames)

def triggerCompareRefreshBudgetRatio (cbGpuPeakNs budgetNs thresholdPermille : Nat) : Bool :=
  if budgetNs == 0 then false
  else
    let q := cbGpuPeakNs / budgetNs
    let r := cbGpuPeakNs % budgetNs
    let tQ := thresholdPermille / 1000
    let tR := thresholdPermille % 1000
    q > tQ || (q == tQ && r * 1000 > budgetNs * tR)

def triggerNextHitchStreak (hasLastOrdinal : Bool)
    (lastOrdinal curOrdinal prevStreak : Nat) : Nat :=
  if !hasLastOrdinal then
    1
  else if curOrdinal == lastOrdinal then
    prevStreak
  else if curOrdinal == lastOrdinal + 1 then
    if prevStreak < 0xFFFFFFFF then prevStreak + 1 else prevStreak
  else
    1

/-- Theorem (`F-TRACE-2.1`): Overflow-free refresh-budget ratio comparator matches
    exact cross-multiplication `cbGpuPeakNs * 1000 > budgetNs * thresholdPermille`. -/
theorem trigger_refresh_budget_ratio_exact
    (cbGpuPeakNs budgetNs thresholdPermille : Nat) (hPos : 0 < budgetNs) :
    triggerCompareRefreshBudgetRatio cbGpuPeakNs budgetNs thresholdPermille = true ↔
    cbGpuPeakNs * 1000 > budgetNs * thresholdPermille := by
  unfold triggerCompareRefreshBudgetRatio
  have hne : (budgetNs == 0) = false := by simp; omega
  simp only [hne, Bool.false_eq_true, ↓reduceIte, Bool.or_eq_true, Bool.and_eq_true,
    beq_iff_eq, decide_eq_true_eq]
  have hcb : cbGpuPeakNs = budgetNs * (cbGpuPeakNs / budgetNs) + cbGpuPeakNs % budgetNs :=
    (Nat.div_add_mod cbGpuPeakNs budgetNs).symm
  have hrem : cbGpuPeakNs % budgetNs < budgetNs := Nat.mod_lt cbGpuPeakNs hPos
  have hthr : thresholdPermille = 1000 * (thresholdPermille / 1000) + thresholdPermille % 1000 :=
    (Nat.div_add_mod thresholdPermille 1000).symm
  have htrem : thresholdPermille % 1000 < 1000 := Nat.mod_lt thresholdPermille (by decide)
  have hlhs : cbGpuPeakNs * 1000 =
      budgetNs * (cbGpuPeakNs / budgetNs * 1000) + cbGpuPeakNs % budgetNs * 1000 := by
    calc cbGpuPeakNs * 1000
      _ = (budgetNs * (cbGpuPeakNs / budgetNs) + cbGpuPeakNs % budgetNs) * 1000 := by rw [← hcb]
      _ = budgetNs * (cbGpuPeakNs / budgetNs) * 1000 + cbGpuPeakNs % budgetNs * 1000 := by
            rw [Nat.add_mul]
      _ = budgetNs * (cbGpuPeakNs / budgetNs * 1000) + cbGpuPeakNs % budgetNs * 1000 := by
            rw [Nat.mul_assoc]
  have hrhs : budgetNs * thresholdPermille =
      budgetNs * (thresholdPermille / 1000 * 1000) + budgetNs * (thresholdPermille % 1000) := by
    calc budgetNs * thresholdPermille
      _ = budgetNs * (1000 * (thresholdPermille / 1000) + thresholdPermille % 1000) := by rw [← hthr]
      _ = budgetNs * (1000 * (thresholdPermille / 1000)) + budgetNs * (thresholdPermille % 1000) := by
            rw [Nat.mul_add]
      _ = budgetNs * (thresholdPermille / 1000 * 1000) + budgetNs * (thresholdPermille % 1000) := by
            rw [Nat.mul_comm 1000 (thresholdPermille / 1000)]
  have hrBound : cbGpuPeakNs % budgetNs * 1000 < budgetNs * 1000 :=
    Nat.mul_lt_mul_of_pos_right hrem (by decide)
  have htBound : budgetNs * (thresholdPermille % 1000) < budgetNs * 1000 :=
    Nat.mul_lt_mul_of_pos_left htrem hPos
  constructor
  · intro h
    rw [hlhs, hrhs]
    rcases h with hgt | ⟨heq, hrg⟩
    · have hmul : budgetNs * ((thresholdPermille / 1000 + 1) * 1000) ≤
          budgetNs * (cbGpuPeakNs / budgetNs * 1000) :=
        Nat.mul_le_mul_left budgetNs (Nat.mul_le_mul_right 1000 hgt)
      have hstep : budgetNs * (thresholdPermille / 1000 * 1000) + budgetNs * 1000 ≤
          budgetNs * (cbGpuPeakNs / budgetNs * 1000) := by
        rw [Nat.add_mul, Nat.one_mul, Nat.mul_add] at hmul
        exact hmul
      exact Nat.lt_of_lt_of_le (Nat.add_lt_add_left htBound _)
        (Nat.le_trans hstep (Nat.le_add_right _ _))
    · rw [heq]
      exact Nat.add_lt_add_left hrg _
  · intro h
    rw [hlhs, hrhs] at h
    by_cases hgt : cbGpuPeakNs / budgetNs > thresholdPermille / 1000
    · exact Or.inl hgt
    · by_cases heq : cbGpuPeakNs / budgetNs = thresholdPermille / 1000
      · rw [heq] at h
        exact Or.inr ⟨heq, Nat.lt_of_add_lt_add_left h⟩
      · have hlt : cbGpuPeakNs / budgetNs + 1 ≤ thresholdPermille / 1000 := by omega
        have hmul : budgetNs * ((cbGpuPeakNs / budgetNs + 1) * 1000) ≤
            budgetNs * (thresholdPermille / 1000 * 1000) :=
          Nat.mul_le_mul_left budgetNs (Nat.mul_le_mul_right 1000 hlt)
        have hstep : budgetNs * (cbGpuPeakNs / budgetNs * 1000) + budgetNs * 1000 ≤
            budgetNs * (thresholdPermille / 1000 * 1000) := by
          rw [Nat.add_mul, Nat.one_mul, Nat.mul_add] at hmul
          exact hmul
        have hcontra : budgetNs * (cbGpuPeakNs / budgetNs * 1000) + cbGpuPeakNs % budgetNs * 1000 <
            budgetNs * (thresholdPermille / 1000 * 1000) + budgetNs * (thresholdPermille % 1000) :=
          Nat.lt_of_lt_of_le (Nat.add_lt_add_left hrBound _)
            (Nat.le_trans hstep (Nat.le_add_right _ _))
        exact False.elim (Nat.lt_asymm h hcontra)

/-- Theorem (`F-TRACE-2.1`): Presented-ordinal hitch streak transition is deterministic:
    first hitch -> 1, duplicate ordinal -> prevStreak, consecutive ordinal -> saturating +1,
    gap/out-of-order -> 1. -/
theorem trigger_hitch_streak_exact
    (hasLastOrdinal : Bool) (lastOrdinal curOrdinal prevStreak : Nat) :
    (hasLastOrdinal = false → triggerNextHitchStreak false lastOrdinal curOrdinal prevStreak = 1) ∧
    (curOrdinal = lastOrdinal → triggerNextHitchStreak true lastOrdinal curOrdinal prevStreak = prevStreak) ∧
    (curOrdinal = lastOrdinal + 1 →
      triggerNextHitchStreak true lastOrdinal curOrdinal prevStreak =
        if prevStreak < 0xFFFFFFFF then prevStreak + 1 else prevStreak) ∧
    (curOrdinal ≠ lastOrdinal → curOrdinal ≠ lastOrdinal + 1 →
      triggerNextHitchStreak true lastOrdinal curOrdinal prevStreak = 1) := by
  refine ⟨fun _ => rfl, ?_, ?_, ?_⟩
  · intro heq; subst heq; simp [triggerNextHitchStreak]
  · intro heq; subst heq; simp [triggerNextHitchStreak]
  · intro h1 h2
    simp [triggerNextHitchStreak, h1, h2]

/-- Negative control: trigger guard omitting cooldown enforcement. -/
def buggyTriggerCanFireIgnoringCooldown (fires maxFires : Nat) : Bool :=
  fires < maxFires

/-- Theorem 7 (`F-TRACE-2.1`): Firing a trigger rule never exceeds `maxFires`. -/
theorem trigger_never_exceeds_max_fires
    (fires maxFires nowNs lastFireNs cooldownMs : Nat)
    (h : triggerCanFireNow fires maxFires nowNs lastFireNs cooldownMs = true) :
    fires + 1 ≤ maxFires := by
  unfold triggerCanFireNow at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  omega

/-- Theorem 8 (`F-TRACE-2.1`): After the first fire, a rule with positive cooldown
    never fires inside `cooldownMs` milliseconds (or if the clock moved backwards). -/
theorem trigger_respects_cooldown
    (fires maxFires nowNs lastFireNs cooldownMs : Nat)
    (hFired : 0 < fires) (hCool : 0 < cooldownMs)
    (h : triggerCanFireNow fires maxFires nowNs lastFireNs cooldownMs = true) :
    lastFireNs ≤ nowNs ∧ cooldownMs * 1000000 ≤ nowNs - lastFireNs := by
  unfold triggerCanFireNow at h
  have hf0 : (fires == 0) = false := by simp; omega
  have hc0 : (cooldownMs == 0) = false := by simp; omega
  simp only [hf0, hc0, Bool.false_or, Bool.and_eq_true, decide_eq_true_eq] at h
  exact ⟨h.2.1, h.2.2⟩

/-- Theorem 9 (`F-TRACE-2.1`): A non-matching sample resets the hysteresis streak to 0,
    and `triggerShouldFireOnStreak` never fires on a zero streak. -/
theorem trigger_hysteresis_resets_on_mismatch (prevStreak consecutiveFrames : Nat) :
    triggerNextStreak false prevStreak = 0 ∧
    triggerShouldFireOnStreak (triggerNextStreak false prevStreak) consecutiveFrames = false := by
  refine ⟨rfl, ?_⟩
  unfold triggerNextStreak triggerShouldFireOnStreak
  cases consecutiveFrames <;> simp

/-- Theorem 10 (`F-TRACE-2.1`): Refresh budget is strictly positive for all sane refresh
    rates (<= 1,000,000,000 Hz, including 0 fallback to 60 Hz), and trigger evaluation
    never interferes with engine state transitions (`runObserved`). -/
theorem trigger_refresh_budget_positive_and_non_interference {E Ev : Type}
    (refreshHz : Nat) (hHz : refreshHz ≤ 1000000000)
    (stepEngine : E → Ev → E) (e0 : E) (obs1 obs2 : ObserverState) (evs : List Ev) :
    0 < triggerRefreshBudgetNs refreshHz ∧
    (runObserved stepEngine (e0, obs1) evs).1 = (runObserved stepEngine (e0, obs2) evs).1 := by
  constructor
  · unfold triggerRefreshBudgetNs
    split
    · decide
    · rename_i hne
      have hpos : 0 < refreshHz := by
        cases refreshHz with
        | zero => simp at hne
        | succ n => omega
      exact Nat.div_pos hHz hpos
  · exact (tracing_observer_non_interference stepEngine e0 obs1 obs2 evs).2

/-- Theorem 11 (`F-TRACE-2.1` negative control): Omitting cooldown lets a rule refire
    immediately at `nowNs = lastFireNs` while `triggerCanFireNow` rejects it. -/
theorem buggy_trigger_ignoring_cooldown_refuted :
    triggerCanFireNow 1 2 5000000 5000000 10 = false ∧
    buggyTriggerCanFireIgnoringCooldown 1 2 = true := by
  decide

/-- Theorem 7 (`F-CORE-4.2`): Failed `HRESULT` calls leave both shadow state and caller
    out-pointer completely untouched (fail-closed atomicity). -/
theorem fail_closed_api_preserves_state_and_out_ptr {S : Type}
    (st nextSt : S) (outPtr nextOut hr : Nat) (hFail : hresultSucceeded hr = false) :
    applyFallibleApiCall st outPtr hr nextSt nextOut = (st, outPtr) := by
  simp [applyFallibleApiCall, hFail]

/-- Theorem 8 (`F-CORE-4.2` negative control): Mapping unknown wire status `0xDEAD` to
    `D3D_OK` silently swallows an error, whereas `decodeBridgeHresult 0xDEAD` fails
    closed to `.genericFail` (`E_FAIL`). -/
theorem buggy_unknown_status_defaulting_to_ok_refuted :
    decodeBridgeHresult 0xDEAD = .genericFail ∧
    hresultSucceeded (statusToHresult (decodeBridgeHresult 0xDEAD)) = false ∧
    buggyDecodeBridgeHresultDefaultOk 0xDEAD = .ok := by
  decide

end Dxmt9Semantics.TracingHresult
