namespace Dxmt9Lifetime

/-!
# Tier 2a: Resource Lifetime, Dual Waterline, Slot Table & Warm Pin Cache (R-VERIF-13.1..13.2)

Pure Lean 4 formalization of:
- `src/dxmt9/resources/dxmt9_mark_reclaim_predicates.hpp` (`canReclaimRecord`, `markStampUpper`)
- `src/dxmt9/resources/dxmt9_replay_waterline.hpp` (`ReplayWaterlineTracker` unbounded protocol)
- `src/d3d9/provider/device_c_warm_pin_cache.hpp` (eviction safety predicate)
- Generation-tagged slot table ABA safety (`kMaxGeneration = 0xffffffff`).
-/

def kMaxGeneration : Nat := 4294967295

def canReclaimRecord (destroyPending : Bool) (lastUsedSeqId completedSeqId : Nat) : Bool :=
  destroyPending && decide (lastUsedSeqId ≤ completedSeqId)

-- W1.4: Unified retirement predicate requiring explicit `replayResident` flag.
def isResourceRetired (lastUsedSeqId completedSeqId : Nat) (replayResident : Bool) : Bool :=
  decide (lastUsedSeqId ≤ completedSeqId) && !replayResident

def canReclaimRetiredRecord (destroyPending : Bool) (lastUsedSeqId completedSeqId : Nat)
    (replayResident : Bool) : Bool :=
  destroyPending && isResourceRetired lastUsedSeqId completedSeqId replayResident

theorem isResourceRetired_sound {lastUsed completed : Nat} {replayResident : Bool}
    (h : isResourceRetired lastUsed completed replayResident = true) :
    lastUsed ≤ completed ∧ replayResident = false := by
  unfold isResourceRetired at h
  simp only [Bool.and_eq_true, decide_eq_true_eq, Bool.not_eq_true'] at h
  exact h

theorem canReclaimRetiredRecord_sound {destroyPending : Bool} {lastUsed completed : Nat}
    {replayResident : Bool}
    (h : canReclaimRetiredRecord destroyPending lastUsed completed replayResident = true) :
    destroyPending = true ∧ lastUsed ≤ completed ∧ replayResident = false := by
  unfold canReclaimRetiredRecord at h
  simp only [Bool.and_eq_true] at h
  exact ⟨h.1, isResourceRetired_sound h.2⟩

def markStampUpper (current stamp : Nat) : Nat :=
  if stamp > current then stamp else current

theorem markStampUpper_monotone (current stamp : Nat) :
    current ≤ markStampUpper current stamp ∧ stamp ≤ markStampUpper current stamp := by
  unfold markStampUpper
  split <;> omega

theorem canReclaimRecord_sound {destroyPending : Bool} {lastUsed completed : Nat}
    (h : canReclaimRecord destroyPending lastUsed completed = true) :
    destroyPending = true ∧ lastUsed ≤ completed := by
  unfold canReclaimRecord at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  exact h

/-! ### Unbounded Replay Waterline Tracker (`ReplayWaterlineTracker`) -/

structure WaterlineState where
  nextToken : Nat := 0
  completedWaterline : Nat := 0
  retired : Nat → Bool := fun _ => false

def advanceWaterlineAux (retired : Nat → Bool) : Nat → Nat → Nat
  | 0, cur => cur
  | fuel + 1, cur =>
    if retired (cur + 1) then
      advanceWaterlineAux retired fuel (cur + 1)
    else
      cur

def beginToken (s : WaterlineState) : WaterlineState × Nat :=
  let tok := s.nextToken + 1
  ({ s with nextToken := tok }, tok)

def endToken (s : WaterlineState) (tok : Nat) : WaterlineState :=
  if tok == 0 || tok ≤ s.completedWaterline then
    s
  else
    let ret' := fun t => if t == tok then true else s.retired t
    let wl' := advanceWaterlineAux ret' s.nextToken s.completedWaterline
    { s with completedWaterline := wl', retired := ret' }

def isResident (s : WaterlineState) (lastReplaySeq : Nat) : Bool :=
  lastReplaySeq > s.completedWaterline

structure WaterlineInv (s : WaterlineState) : Prop where
  wlLeNext : s.completedWaterline ≤ s.nextToken
  allBelowRetired : ∀ t, 1 ≤ t → t ≤ s.completedWaterline → s.retired t = true
  noneAboveNext : ∀ t, t > s.nextToken → s.retired t = false

theorem advanceWaterlineAux_preserves (retired : Nat → Bool) (nextTok : Nat)
    (hAbove : ∀ t, t > nextTok → retired t = false) :
    ∀ fuel cur, cur ≤ nextTok →
      (∀ t, 1 ≤ t → t ≤ cur → retired t = true) →
      let cur' := advanceWaterlineAux retired fuel cur
      cur ≤ cur' ∧ cur' ≤ nextTok ∧ ∀ t, 1 ≤ t → t ≤ cur' → retired t = true := by
  intro fuel
  induction fuel with
  | zero =>
    intro cur hle hall
    exact ⟨Nat.le_refl _, hle, hall⟩
  | succ fuel ih =>
    intro cur hle hall
    unfold advanceWaterlineAux
    cases hr : retired (cur + 1)
    · simp only [Bool.false_eq_true, ↓reduceIte]
      exact ⟨Nat.le_refl _, hle, hall⟩
    · simp only [↓reduceIte]
      have hnextLe : cur + 1 ≤ nextTok := by
        by_cases h : cur + 1 ≤ nextTok
        · exact h
        · have := hAbove (cur + 1) (by omega)
          rw [this] at hr; cases hr
      have hall' : ∀ t, 1 ≤ t → t ≤ cur + 1 → retired t = true := by
        intro t ht1 ht2
        by_cases hteq : t = cur + 1
        · subst hteq; exact hr
        · exact hall t ht1 (by omega)
      rcases ih (cur + 1) hnextLe hall' with ⟨h1, h2, h3⟩
      exact ⟨by omega, h2, h3⟩

theorem waterline_init_inv : WaterlineInv {} where
  wlLeNext := Nat.le_refl 0
  allBelowRetired := fun _ h1 h2 => by dsimp only at h2; omega
  noneAboveNext := fun _ _ => rfl

theorem waterline_beginToken_inv {s : WaterlineState} (hInv : WaterlineInv s) :
    WaterlineInv (beginToken s).1 where
  wlLeNext := Nat.le_succ_of_le hInv.wlLeNext
  allBelowRetired := hInv.allBelowRetired
  noneAboveNext := fun t ht => hInv.noneAboveNext t (by unfold beginToken at ht; dsimp only at ht; omega)

theorem waterline_endToken_inv {s : WaterlineState} (hInv : WaterlineInv s)
    (tok : Nat) (hIssued : tok ≤ s.nextToken) :
    WaterlineInv (endToken s tok) := by
  unfold endToken
  split
  · exact hInv
  · dsimp only
    let ret' := fun t => if t == tok then true else s.retired t
    have hAbove' : ∀ t, t > s.nextToken → ret' t = false := by
      intro t ht
      have hne : (t == tok) = false := beq_false_of_ne (by omega)
      simp only [ret', hne, Bool.false_eq_true, ↓reduceIte]
      exact hInv.noneAboveNext t ht
    have hAll' : ∀ t, 1 ≤ t → t ≤ s.completedWaterline → ret' t = true := by
      intro t ht1 ht2
      by_cases hteq : t = tok
      · subst hteq; simp [ret']
      · have hnef : (t == tok) = false := beq_false_of_ne hteq
        simp only [ret', hnef, Bool.false_eq_true, ↓reduceIte]
        exact hInv.allBelowRetired t ht1 ht2
    have hAdv := advanceWaterlineAux_preserves ret' s.nextToken hAbove'
      s.nextToken s.completedWaterline hInv.wlLeNext hAll'
    exact ⟨hAdv.2.1, hAdv.2.2, hAbove'⟩

/-- Any issued unretired token `tok ≥ 1` with `retired tok = false` is ALWAYS strictly resident
(`isResident s tok = true`), so replay-resident resources are never reclaimed early. -/
theorem waterline_unretired_is_resident {s : WaterlineState} (hInv : WaterlineInv s)
    {tok : Nat} (hpos : 1 ≤ tok) (hUnret : s.retired tok = false) :
    isResident s tok = true := by
  unfold isResident
  simp only [decide_eq_true_eq]
  by_cases hle : tok ≤ s.completedWaterline
  · have hret := hInv.allBelowRetired tok hpos hle
    rw [hUnret] at hret
    cases hret
  · omega

/-! ### Warm Pin Cache Eviction Gate & Generation-Tagged Slot Table ABA Safety -/

def canEvictWarmPin (occupied : Bool) (activeCaptures lastUsedSeqId completedSeqId : Nat) : Bool :=
  occupied && activeCaptures == 0 && decide (lastUsedSeqId ≤ completedSeqId)

theorem warmPin_eviction_safe {occ : Bool} {act lastUsed completed : Nat}
    (h : canEvictWarmPin occ act lastUsed completed = true) :
    occ = true ∧ act = 0 ∧ lastUsed ≤ completed := by
  unfold canEvictWarmPin at h
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h
  exact ⟨h.1.1, h.1.2, h.2⟩

structure GenSlot where
  generation : Nat := 1
  live : Bool := false
  retired : Bool := false
  deriving Repr, DecidableEq, BEq

def slotLookup (s : GenSlot) (queryGen : Nat) : Bool :=
  s.live && !s.retired && queryGen != 0 && s.generation == queryGen

def slotFree (s : GenSlot) : GenSlot :=
  if s.generation ≥ kMaxGeneration then
    { s with live := false, retired := true }
  else
    { generation := s.generation + 1, live := false, retired := false }

/-- Freeing a slot invalidates its previous generation forever (strict increment or retirement). -/
theorem slotFree_invalidates_old_gen (s : GenSlot) :
    slotLookup (slotFree s) s.generation = false ∧
    ((slotFree s).retired = true ∨ (slotFree s).generation > s.generation) := by
  unfold slotFree slotLookup
  split
  · exact ⟨by simp, Or.inl rfl⟩
  · exact ⟨by simp, Or.inr (by dsimp only; omega)⟩

/-! ### Readback Staging Buffer Pool & Source Residency Policy (`readbackSurface`) -/

def kReadbackStagingMinSlotBytes : Nat := 4096
def kReadbackStagingMaxPooledBytes : Nat := 4194304
def kReadbackStagingMaxTotalBytes : Nat := 8388608
def kReadbackStagingMaxSlots : Nat := 4

/-- Maps a requested readback byte count to a pooled power-of-two slot size in
    `[4 KiB, 4 MiB]`, or `0` when empty or oversized (transient fallback). -/
def readbackStagingBucketBytes (requestedBytes : Nat) : Nat :=
  if requestedBytes == 0 || requestedBytes > kReadbackStagingMaxPooledBytes then 0
  else if requestedBytes ≤ 4096 then 4096
  else if requestedBytes ≤ 8192 then 8192
  else if requestedBytes ≤ 16384 then 16384
  else if requestedBytes ≤ 32768 then 32768
  else if requestedBytes ≤ 65536 then 65536
  else if requestedBytes ≤ 131072 then 131072
  else if requestedBytes ≤ 262144 then 262144
  else if requestedBytes ≤ 524288 then 524288
  else if requestedBytes ≤ 1048576 then 1048576
  else if requestedBytes ≤ 2097152 then 2097152
  else 4194304

/-- Slot states: `0=Empty`, `1=Idle`, `2=CheckedOut`, `3=Retired`. -/
def readbackStagingSlotCanReuse (stateCode slotCapacityBytes bucketBytes
    lastUsedSeq completedSeq : Nat) : Bool :=
  stateCode == 1 && bucketBytes > 0 &&
  bucketBytes ≤ kReadbackStagingMaxPooledBytes &&
  slotCapacityBytes ≥ bucketBytes &&
  slotCapacityBytes - bucketBytes ≤ bucketBytes &&
  decide (lastUsedSeq ≤ completedSeq)

/-- Fail-closed release transition: unsubmitted (`submittedSeq == 0`) or confirmed
    GPU completion returns to `Idle (1)`; otherwise `Retired (3)`. -/
def readbackStagingReleaseNextState (submittedSeq : Nat) (gpuCompleted : Bool) : Nat :=
  if submittedSeq == 0 || gpuCompleted then 1 else 3

def readbackStagingCanReclaimRetired (stateCode retireAfterSeq completedSeq : Nat) : Bool :=
  stateCode == 3 && decide (retireAfterSeq ≤ completedSeq)

def readbackStagingCanEvictSlot (stateCode lastUsedSeq completedSeq : Nat) : Bool :=
  stateCode == 1 && decide (lastUsedSeq ≤ completedSeq)

def readbackStagingFitsBudget (liveSlots totalPooledBytes bucketBytes : Nat) : Bool :=
  bucketBytes > 0 && bucketBytes ≤ kReadbackStagingMaxPooledBytes &&
  liveSlots < kReadbackStagingMaxSlots &&
  bucketBytes ≤ kReadbackStagingMaxTotalBytes &&
  totalPooledBytes ≤ kReadbackStagingMaxTotalBytes - bucketBytes

/-- Source residency pinning mode for `readbackSurface`:
    `0=StaticDirect`, `1=StaticHeap`, `2=TransientView`. -/
def readbackSourceResidencyMode (isAlias hasResolve aliasUsesParentTexture
    parentIsHeapBacked hasParentHeap : Bool) : Nat :=
  if !isAlias || hasResolve then 0
  else if !aliasUsesParentTexture then 2
  else if parentIsHeapBacked then (if hasParentHeap then 1 else 2)
  else 0

theorem readbackStagingBucketBytes_zero_or_oversized (n : Nat)
    (h : n = 0 ∨ n > kReadbackStagingMaxPooledBytes) :
    readbackStagingBucketBytes n = 0 := by
  unfold readbackStagingBucketBytes kReadbackStagingMaxPooledBytes at *
  rcases h with rfl | hgt
  · simp
  · have hcond : (n == 0 || decide (n > 4194304)) = true := by simp [hgt]
    simp [hcond]

theorem readbackStagingBucketBytes_sound (n : Nat)
    (hPos : 0 < n) (hMax : n ≤ kReadbackStagingMaxPooledBytes) :
    let b := readbackStagingBucketBytes n
    n ≤ b ∧ kReadbackStagingMinSlotBytes ≤ b ∧ b ≤ kReadbackStagingMaxPooledBytes ∧
    b ≤ max (2 * n) kReadbackStagingMinSlotBytes := by
  unfold readbackStagingBucketBytes kReadbackStagingMinSlotBytes kReadbackStagingMaxPooledBytes at *
  have hNoZero : (n == 0) = false := beq_false_of_ne (by omega)
  have hNoGt : ¬(n > 4194304) := by omega
  simp only [hNoZero, Bool.false_or, hNoGt, decide_false, Bool.false_eq_true, ↓reduceIte]
  repeat (first | omega | split)

private theorem le_ite_of_le {P : Prop} [Decidable P] {k lo hi : Nat}
    (h1 : k ≤ lo) (h2 : k ≤ hi) : k ≤ if P then lo else hi := by
  by_cases h : P <;> simp [h, h1, h2]

private theorem ite_bucket_mono_step {a b cut val fa fb : Nat}
    (hab : a ≤ b) (hMin : val ≤ fb) (hMono : fa ≤ fb) :
    (if a ≤ cut then val else fa) ≤ (if b ≤ cut then val else fb) := by
  by_cases ha : a ≤ cut
  · by_cases hb : b ≤ cut
    · simp [ha, hb]
    · simp only [ha, hb, ↓reduceIte]; exact hMin
  · have hb : ¬ b ≤ cut := by omega
    simp only [ha, hb, ↓reduceIte]; exact hMono

theorem readbackStagingBucketBytes_monotone (a b : Nat)
    (hab : a ≤ b) (hb : b ≤ kReadbackStagingMaxPooledBytes) :
    readbackStagingBucketBytes a ≤ readbackStagingBucketBytes b := by
  unfold readbackStagingBucketBytes kReadbackStagingMaxPooledBytes at *
  by_cases ha0 : a = 0
  · simp [ha0]
  · have hb0 : b ≠ 0 := by omega
    have haBeq : (a == 0) = false := beq_false_of_ne ha0
    have hbBeq : (b == 0) = false := beq_false_of_ne hb0
    have haGt : ¬(a > 4194304) := by omega
    have hbGt : ¬(b > 4194304) := by omega
    simp only [haBeq, hbBeq, Bool.false_or, haGt, hbGt, decide_false, Bool.false_eq_true,
               ↓reduceIte]
    refine ite_bucket_mono_step hab ?_ ?_
    · repeat (first | apply le_ite_of_le | decide)
    refine ite_bucket_mono_step hab ?_ ?_
    · repeat (first | apply le_ite_of_le | decide)
    refine ite_bucket_mono_step hab ?_ ?_
    · repeat (first | apply le_ite_of_le | decide)
    refine ite_bucket_mono_step hab ?_ ?_
    · repeat (first | apply le_ite_of_le | decide)
    refine ite_bucket_mono_step hab ?_ ?_
    · repeat (first | apply le_ite_of_le | decide)
    refine ite_bucket_mono_step hab ?_ ?_
    · repeat (first | apply le_ite_of_le | decide)
    refine ite_bucket_mono_step hab ?_ ?_
    · repeat (first | apply le_ite_of_le | decide)
    refine ite_bucket_mono_step hab ?_ ?_
    · repeat (first | apply le_ite_of_le | decide)
    refine ite_bucket_mono_step hab ?_ ?_
    · repeat (first | apply le_ite_of_le | decide)
    exact ite_bucket_mono_step hab (by decide) (by decide)

theorem readbackStagingSlotCanReuse_sound {stateCode cap bucket lastUsed completed : Nat}
    (h : readbackStagingSlotCanReuse stateCode cap bucket lastUsed completed = true) :
    stateCode = 1 ∧ bucket > 0 ∧ cap ≥ bucket ∧ cap ≤ bucket * 2 ∧ lastUsed ≤ completed := by
  unfold readbackStagingSlotCanReuse at h
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h
  exact ⟨h.1.1.1.1.1, h.1.1.1.1.2, h.1.1.2, by omega, h.2⟩

theorem readbackStagingReleaseNextState_failClosed {submittedSeq : Nat} {gpuCompleted : Bool}
    (hSub : submittedSeq > 0) (hInc : gpuCompleted = false) :
    readbackStagingReleaseNextState submittedSeq gpuCompleted = 3 := by
  unfold readbackStagingReleaseNextState
  have hNe : submittedSeq ≠ 0 := by omega
  simp [hNe, hInc]

theorem readbackStagingCanReclaimRetired_sound {stateCode retireAfter completed : Nat}
    (h : readbackStagingCanReclaimRetired stateCode retireAfter completed = true) :
    stateCode = 3 ∧ retireAfter ≤ completed := by
  unfold readbackStagingCanReclaimRetired at h
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h
  exact h

theorem readbackStagingCanEvictSlot_sound {stateCode lastUsed completed : Nat}
    (h : readbackStagingCanEvictSlot stateCode lastUsed completed = true) :
    stateCode = 1 ∧ lastUsed ≤ completed := by
  unfold readbackStagingCanEvictSlot at h
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h
  exact h

theorem readbackStagingFitsBudget_bounds {liveSlots totalBytes bucketBytes : Nat}
    (h : readbackStagingFitsBudget liveSlots totalBytes bucketBytes = true) :
    bucketBytes > 0 ∧ bucketBytes ≤ kReadbackStagingMaxPooledBytes ∧
    liveSlots < kReadbackStagingMaxSlots ∧
    totalBytes + bucketBytes ≤ kReadbackStagingMaxTotalBytes := by
  unfold readbackStagingFitsBudget at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  exact ⟨h.1.1.1.1, h.1.1.1.2, h.1.1.2, by omega⟩

theorem readbackSourceResidencyMode_view_transient
    {isAlias hasResolve aliasUsesParent parentIsHeap hasParentHeap : Bool}
    (hAlias : isAlias = true) (hNoResolve : hasResolve = false) (hView : aliasUsesParent = false) :
    readbackSourceResidencyMode isAlias hasResolve aliasUsesParent parentIsHeap hasParentHeap = 2 := by
  unfold readbackSourceResidencyMode
  simp [hAlias, hNoResolve, hView]

end Dxmt9Lifetime
