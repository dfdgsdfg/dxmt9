namespace Dxmt9Rings.BumpRingPolicy

/-!
# Metal Backend Shared Bump Ring Policy (R-VERIF-10.6)

Pure Lean 4 formalization of:
- `src/dxmt9/metal/dxmt9_bump_ring_policy.hpp`
  (`alignUpPow2Checked`, `findFreeAlignedOffset`, `computeNextRingSegmentCapacity`,
   `shouldPoolCompletedRingSegment`, `isPooledSegmentExpired`)
- `src/dxmt9/metal/dxmt9_direct_metal_backend_internal.hpp`
  (`SharedBumpRingState::noteReusedSlice`)
-/

def u64Max : Nat := 18446744073709551615
def kAdHocAlign : Nat := 65536
def kMaxReusedSpans : Nat := 8
def kMergeGap : Nat := 65536

structure BumpRingSpan where
  lo : Nat
  hi : Nat
  deriving Repr, DecidableEq, BEq

def isPow2 (a : Nat) : Bool :=
  a > 0 && (a &&& (a - 1)) == 0

theorem isPow2_pos {a : Nat} (h : isPow2 a = true) : 0 < a := by
  unfold isPow2 at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  exact h.1

/-- Checked alignment to a power of two within `uint64_t` range.
For power-of-two `align`, `((value + mask) / align) * align` is bit-identical to
`(value + mask) & ~mask`. -/
def alignUpPow2Checked (value align : Nat) : Option Nat :=
  if !isPow2 align then
    none
  else
    let mask := align - 1
    if value > u64Max - mask then
      none
    else
      some (((value + mask) / align) * align)

theorem alignUpPow2Checked_ge {value align r : Nat}
    (h : alignUpPow2Checked value align = some r) : value ≤ r := by
  unfold alignUpPow2Checked at h
  split at h
  · cases h
  · rename_i hpow
    have hpow' : isPow2 align = true := by
      cases hp : isPow2 align <;> simp_all
    have hpos : 0 < align := isPow2_pos hpow'
    dsimp only at h
    split at h
    · cases h
    · injection h with hr
      subst hr
      have hdiv := Nat.div_add_mod (value + (align - 1)) align
      have hmod : (value + (align - 1)) % align < align := Nat.mod_lt _ hpos
      have hcomm : (value + (align - 1)) / align * align = align * ((value + (align - 1)) / align) :=
        Nat.mul_comm _ _
      omega

theorem alignUpPow2Checked_dvd {value align r : Nat}
    (h : alignUpPow2Checked value align = some r) : align ∣ r := by
  unfold alignUpPow2Checked at h
  split at h
  · cases h
  · dsimp only at h
    split at h
    · cases h
    · injection h with hr
      subst hr
      exact ⟨(value + (align - 1)) / align, Nat.mul_comm _ _⟩

theorem alignUpPow2Checked_min {value align r x : Nat}
    (h : alignUpPow2Checked value align = some r)
    (hle : value ≤ x) (hdvd : align ∣ x) : r ≤ x := by
  unfold alignUpPow2Checked at h
  split at h
  · cases h
  · rename_i hpow
    have hpow' : isPow2 align = true := by
      cases hp : isPow2 align <;> simp_all
    have hpos : 0 < align := isPow2_pos hpow'
    dsimp only at h
    split at h
    · cases h
    · injection h with hr
      subst hr
      rcases hdvd with ⟨k, rfl⟩
      have hq : (value + (align - 1)) / align ≤ k := by
        rw [Nat.div_le_iff_le_mul_add_pred hpos]
        omega
      calc ((value + (align - 1)) / align) * align
          ≤ k * align := Nat.mul_le_mul_right align hq
        _ = align * k := Nat.mul_comm k align

def spanOverlaps (cand payloadBytes : Nat) (sp : BumpRingSpan) : Bool :=
  sp.lo < sp.hi && cand < sp.hi && cand + payloadBytes > sp.lo

def scanBlocking (cand payloadBytes : Nat) : List BumpRingSpan → Option Nat
  | [] => none
  | sp :: rest =>
    let tail := scanBlocking cand payloadBytes rest
    if spanOverlaps cand payloadBytes sp then
      match tail with
      | none => some sp.hi
      | some m => some (max sp.hi m)
    else
      tail

theorem scanBlocking_none_iff {cand payloadBytes : Nat} {spans : List BumpRingSpan} :
    scanBlocking cand payloadBytes spans = none ↔
      ∀ sp ∈ spans, spanOverlaps cand payloadBytes sp = false := by
  induction spans with
  | nil => simp [scanBlocking]
  | cons sp rest ih =>
    unfold scanBlocking
    cases hov : spanOverlaps cand payloadBytes sp
    · simp only [Bool.false_eq_true, ↓reduceIte, List.mem_cons, forall_eq_or_imp, hov, true_and]
      exact ih
    · simp only [↓reduceIte, List.mem_cons, forall_eq_or_imp, hov, Bool.true_eq_false, false_and,
        iff_false]
      cases scanBlocking cand payloadBytes rest <;> simp

theorem scanBlocking_some_exists {cand payloadBytes maxEnd : Nat} {spans : List BumpRingSpan}
    (h : scanBlocking cand payloadBytes spans = some maxEnd) :
    ∃ sp ∈ spans, spanOverlaps cand payloadBytes sp = true ∧ sp.hi = maxEnd := by
  induction spans generalizing maxEnd with
  | nil => simp [scanBlocking] at h
  | cons sp rest ih =>
    unfold scanBlocking at h
    cases hov : spanOverlaps cand payloadBytes sp
    · simp only [hov, Bool.false_eq_true, ↓reduceIte] at h
      rcases ih h with ⟨sp', hmem, hov', hhi⟩
      exact ⟨sp', List.mem_cons_of_mem _ hmem, hov', hhi⟩
    · simp only [hov, ↓reduceIte] at h
      cases htail : scanBlocking cand payloadBytes rest with
      | none =>
        rw [htail] at h
        injection h with heq
        exact ⟨sp, List.mem_cons_self, hov, heq⟩
      | some m =>
        rw [htail] at h
        injection h with heq
        by_cases hcmp : sp.hi ≥ m
        · have hmax : max sp.hi m = sp.hi := Nat.max_eq_left hcmp
          rw [hmax] at heq
          exact ⟨sp, List.mem_cons_self, hov, heq⟩
        · have hmax : max sp.hi m = m := Nat.max_eq_right (Nat.le_of_not_ge hcmp)
          rw [hmax] at heq
          rcases ih htail with ⟨sp', hmem, hov', hhi⟩
          exact ⟨sp', List.mem_cons_of_mem _ hmem, hov', hhi.trans heq⟩

def findFreeLoop (capacity align payloadBytes requiredTail : Nat)
    (spans : List BumpRingSpan) : Nat → Nat → Option Nat
  | 0, _ => none
  | iter + 1, cand =>
    if cand > capacity || requiredTail > capacity - cand then
      none
    else
      match scanBlocking cand payloadBytes spans with
      | none => some cand
      | some maxBlockingEnd =>
        match alignUpPow2Checked maxBlockingEnd align with
        | none => none
        | some nextCand =>
          if nextCand ≤ cand then none
          else findFreeLoop capacity align payloadBytes requiredTail spans iter nextCand

def findFreeAlignedOffset (startOffset capacity align payloadBytes requiredTail : Nat)
    (spans : List BumpRingSpan) : Option Nat :=
  if capacity == 0 || payloadBytes == 0 || requiredTail < payloadBytes then
    none
  else
    match alignUpPow2Checked startOffset align with
    | none => none
    | some alignedStart =>
      findFreeLoop capacity align payloadBytes requiredTail spans (spans.length + 1) alignedStart

/-- Soundness of `findFreeLoop`: any returned offset is `≥ cand`, aligned, fits within
`capacity` with `requiredTail`, and is disjoint from every protected span. -/
theorem findFreeLoop_sound {capacity align payloadBytes requiredTail iter cand off : Nat}
    {spans : List BumpRingSpan}
    (hdvd0 : align ∣ cand)
    (h : findFreeLoop capacity align payloadBytes requiredTail spans iter cand = some off) :
    cand ≤ off ∧ align ∣ off ∧ off + requiredTail ≤ capacity ∧
      ∀ sp ∈ spans, spanOverlaps off payloadBytes sp = false := by
  induction iter generalizing cand with
  | zero => simp [findFreeLoop] at h
  | succ iter ih =>
    unfold findFreeLoop at h
    split at h
    · cases h
    · rename_i hfit
      simp only [Bool.or_eq_true, decide_eq_true_eq, not_or] at hfit
      cases hscan : scanBlocking cand payloadBytes spans with
      | none =>
        rw [hscan] at h
        dsimp only at h
        injection h with heq
        subst heq
        refine ⟨Nat.le_refl _, hdvd0, ?_, scanBlocking_none_iff.mp hscan⟩
        omega
      | some maxEnd =>
        rw [hscan] at h
        dsimp only at h
        cases hnext : alignUpPow2Checked maxEnd align with
        | none => rw [hnext] at h; cases h
        | some nextCand =>
          rw [hnext] at h
          dsimp only at h
          split at h
          · cases h
          · rename_i hgt
            have hdvdNext : align ∣ nextCand := alignUpPow2Checked_dvd hnext
            rcases ih hdvdNext h with ⟨hle, hdvd, hcap, hdisj⟩
            exact ⟨by omega, hdvd, hcap, hdisj⟩

theorem findFreeAlignedOffset_sound
    {startOffset capacity align payloadBytes requiredTail off : Nat}
    {spans : List BumpRingSpan}
    (h : findFreeAlignedOffset startOffset capacity align payloadBytes requiredTail spans = some off) :
    startOffset ≤ off ∧ align ∣ off ∧ off + requiredTail ≤ capacity ∧
      ∀ sp ∈ spans, spanOverlaps off payloadBytes sp = false := by
  unfold findFreeAlignedOffset at h
  split at h
  · cases h
  · cases hstart : alignUpPow2Checked startOffset align with
    | none => rw [hstart] at h; cases h
    | some alignedStart =>
      rw [hstart] at h
      have hge := alignUpPow2Checked_ge hstart
      have hdvd := alignUpPow2Checked_dvd hstart
      rcases findFreeLoop_sound hdvd h with ⟨hle, hdvdOff, hcap, hdisj⟩
      exact ⟨Nat.le_trans hge hle, hdvdOff, hcap, hdisj⟩

/-- Minimality of `findFreeLoop`: any valid aligned offset `x ≥ cand` that is disjoint from
all spans must satisfy `off ≤ x`. -/
theorem findFreeLoop_minimal {capacity align payloadBytes requiredTail iter cand off x : Nat}
    {spans : List BumpRingSpan}
    (h : findFreeLoop capacity align payloadBytes requiredTail spans iter cand = some off)
    (hxGe : cand ≤ x) (hxDvd : align ∣ x)
    (hxDisj : ∀ sp ∈ spans, spanOverlaps x payloadBytes sp = false) :
    off ≤ x := by
  induction iter generalizing cand with
  | zero => simp [findFreeLoop] at h
  | succ iter ih =>
    unfold findFreeLoop at h
    split at h
    · cases h
    · cases hscan : scanBlocking cand payloadBytes spans with
      | none =>
        rw [hscan] at h
        dsimp only at h
        injection h with heq
        subst heq
        exact hxGe
      | some maxEnd =>
        rw [hscan] at h
        dsimp only at h
        cases hnext : alignUpPow2Checked maxEnd align with
        | none => rw [hnext] at h; cases h
        | some nextCand =>
          rw [hnext] at h
          dsimp only at h
          split at h
          · cases h
          · rcases scanBlocking_some_exists hscan with ⟨sp, hmem, hov, hhi⟩
            have hxNo := hxDisj sp hmem
            unfold spanOverlaps at hov hxNo
            simp only [Bool.and_eq_true, decide_eq_true_eq] at hov
            simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not] at hxNo
            have hxGeEnd : maxEnd ≤ x := by
              rw [← hhi]
              omega
            have hxGeNext : nextCand ≤ x := alignUpPow2Checked_min hnext hxGeEnd hxDvd
            exact ih h hxGeNext

theorem findFreeAlignedOffset_minimal
    {startOffset capacity align payloadBytes requiredTail off x : Nat}
    {spans : List BumpRingSpan}
    (h : findFreeAlignedOffset startOffset capacity align payloadBytes requiredTail spans = some off)
    (hxGe : startOffset ≤ x) (hxDvd : align ∣ x)
    (hxDisj : ∀ sp ∈ spans, spanOverlaps x payloadBytes sp = false) :
    off ≤ x := by
  unfold findFreeAlignedOffset at h
  split at h
  · cases h
  · cases hstart : alignUpPow2Checked startOffset align with
    | none => rw [hstart] at h; cases h
    | some alignedStart =>
      rw [hstart] at h
      have hxGeStart : alignedStart ≤ x := alignUpPow2Checked_min hstart hxGe hxDvd
      exact findFreeLoop_minimal h hxGeStart hxDvd hxDisj

/-- Count of spans whose `hi > cand` (i.e. spans still capable of blocking `≥ cand`). -/
def remainingSpanCount (cand : Nat) (spans : List BumpRingSpan) : Nat :=
  (spans.filter (fun sp => decide (cand < sp.hi))).length

theorem remainingSpanCount_le_length (cand : Nat) (spans : List BumpRingSpan) :
    remainingSpanCount cand spans ≤ spans.length :=
  List.length_filter_le _ _

theorem remainingSpanCount_antitone {cand nextCand : Nat} (hgt : cand < nextCand)
    (spans : List BumpRingSpan) :
    remainingSpanCount nextCand spans ≤ remainingSpanCount cand spans := by
  induction spans with
  | nil => simp [remainingSpanCount]
  | cons s rs ihr =>
    unfold remainingSpanCount
    simp only [List.filter_cons]
    by_cases hc : cand < s.hi
    · by_cases hn : nextCand < s.hi
      · simp [hc, hn]; exact ihr
      · simp [hc, hn]; exact Nat.le_succ_of_le ihr
    · have hn : ¬(nextCand < s.hi) := by omega
      simp [hc, hn]; exact ihr

theorem remainingSpanCount_strict_lt {cand nextCand : Nat} {spans : List BumpRingSpan}
    (hgt : cand < nextCand)
    (hex : ∃ sp ∈ spans, cand < sp.hi ∧ sp.hi ≤ nextCand) :
    remainingSpanCount nextCand spans < remainingSpanCount cand spans := by
  induction spans with
  | nil =>
    rcases hex with ⟨_, hmem, _⟩
    cases hmem
  | cons sp rest ih =>
    unfold remainingSpanCount
    simp only [List.filter_cons]
    rcases hex with ⟨sp0, hmem0, hlt0, hle0⟩
    rcases List.mem_cons.mp hmem0 with hEqSp | hmemRest
    · subst hEqSp
      have h1 : decide (cand < sp0.hi) = true := decide_eq_true hlt0
      have h2 : decide (nextCand < sp0.hi) = false := decide_eq_false (by omega)
      rw [h1, h2]
      exact Nat.lt_succ_of_le (remainingSpanCount_antitone hgt rest)
    · have hih := ih ⟨sp0, hmemRest, hlt0, hle0⟩
      unfold remainingSpanCount at hih
      by_cases hc : cand < sp.hi
      · by_cases hn : nextCand < sp.hi
        · simp [hc, hn]; exact hih
        · simp [hc, hn]; exact Nat.lt_succ_of_lt hih
      · have hn : ¬(nextCand < sp.hi) := by omega
        simp [hc, hn]; exact hih

/-- Completeness of `findFreeLoop`: if a valid aligned offset `x ≥ cand` exists within `u64Max`
and `remainingSpanCount cand spans < iter`, `findFreeLoop` always returns `some off`. -/
theorem findFreeLoop_complete {capacity align payloadBytes requiredTail iter cand x : Nat}
    {spans : List BumpRingSpan}
    (hrem : remainingSpanCount cand spans < iter)
    (hpow : isPow2 align = true)
    (hxCap : x + requiredTail ≤ capacity)
    (hxU64 : x + (align - 1) ≤ u64Max)
    (hxGe : cand ≤ x) (hxDvd : align ∣ x)
    (hxDisj : ∀ sp ∈ spans, spanOverlaps x payloadBytes sp = false) :
    ∃ off, findFreeLoop capacity align payloadBytes requiredTail spans iter cand = some off := by
  induction iter generalizing cand with
  | zero => omega
  | succ iter ih =>
    unfold findFreeLoop
    have hnotFail : (cand > capacity || requiredTail > capacity - cand) = false := by
      simp only [Bool.or_eq_false_iff, decide_eq_false_iff_not]
      omega
    rw [hnotFail]
    simp only [Bool.false_eq_true, ↓reduceIte]
    cases hscan : scanBlocking cand payloadBytes spans with
    | none => exact ⟨cand, rfl⟩
    | some maxEnd =>
      dsimp only
      rcases scanBlocking_some_exists hscan with ⟨sp, hmem, hov, hhi⟩
      have hxNo := hxDisj sp hmem
      unfold spanOverlaps at hov hxNo
      simp only [Bool.and_eq_true, decide_eq_true_eq] at hov
      simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not] at hxNo
      have hcandLtEnd : cand < maxEnd := by rw [← hhi]; exact hov.1.2
      have hxGeEnd : maxEnd ≤ x := by rw [← hhi]; omega
      have halignSome : ∃ nextCand, alignUpPow2Checked maxEnd align = some nextCand := by
        unfold alignUpPow2Checked
        rw [hpow]
        simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte]
        have hnotOv : ¬(maxEnd > u64Max - (align - 1)) := by omega
        simp only [hnotOv, ↓reduceIte]
        exact ⟨_, rfl⟩
      rcases halignSome with ⟨nextCand, hnext⟩
      rw [hnext]
      dsimp only
      have hnextGeEnd : maxEnd ≤ nextCand := alignUpPow2Checked_ge hnext
      have hnextGtCand : ¬(nextCand ≤ cand) := by omega
      simp only [hnextGtCand, ↓reduceIte]
      have hxGeNext : nextCand ≤ x := alignUpPow2Checked_min hnext hxGeEnd hxDvd
      have hremLt : remainingSpanCount nextCand spans < remainingSpanCount cand spans :=
        remainingSpanCount_strict_lt (by omega) ⟨sp, hmem, hov.1.2, by rw [hhi]; exact hnextGeEnd⟩
      exact ih (by omega) hxGeNext

theorem findFreeAlignedOffset_complete
    {startOffset capacity align payloadBytes requiredTail x : Nat}
    {spans : List BumpRingSpan}
    (hcapPos : capacity > 0) (hpayPos : payloadBytes > 0) (htailGe : payloadBytes ≤ requiredTail)
    (hpow : isPow2 align = true)
    (hxCap : x + requiredTail ≤ capacity)
    (hxU64 : x + (align - 1) ≤ u64Max)
    (hxGe : startOffset ≤ x) (hxDvd : align ∣ x)
    (hxDisj : ∀ sp ∈ spans, spanOverlaps x payloadBytes sp = false) :
    ∃ off, findFreeAlignedOffset startOffset capacity align payloadBytes requiredTail spans = some off := by
  unfold findFreeAlignedOffset
  have hpre : (capacity == 0 || payloadBytes == 0 || requiredTail < payloadBytes) = false := by
    simp only [Bool.or_eq_false_iff, beq_eq_false_iff_ne, decide_eq_false_iff_not]
    omega
  rw [hpre]
  simp only [Bool.false_eq_true, ↓reduceIte]
  have hstartSome : ∃ alignedStart, alignUpPow2Checked startOffset align = some alignedStart := by
    unfold alignUpPow2Checked
    rw [hpow]
    simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte]
    have hnotOv : ¬(startOffset > u64Max - (align - 1)) := by omega
    simp only [hnotOv, ↓reduceIte]
    exact ⟨_, rfl⟩
  rcases hstartSome with ⟨alignedStart, hstart⟩
  rw [hstart]
  have hxGeStart : alignedStart ≤ x := alignUpPow2Checked_min hstart hxGe hxDvd
  have hrem : remainingSpanCount alignedStart spans < spans.length + 1 :=
    Nat.lt_succ_of_le (remainingSpanCount_le_length _ _)
  exact findFreeLoop_complete hrem hpow hxCap hxU64 hxGeStart hxDvd hxDisj

/-! ### Segment Capacity Growth & Pooling Policy -/

def doubleCapLoop (requiredTail effectiveMax : Nat) : Nat → Nat → Nat
  | 0, cap => cap
  | fuel + 1, cap =>
    if cap < requiredTail && cap < effectiveMax then
      let next := if cap ≤ effectiveMax / 2 then cap * 2 else effectiveMax
      doubleCapLoop requiredTail effectiveMax fuel next
    else
      cap

def computeNextRingSegmentCapacity
    (currentCapacity initialCapacity maxSegmentCapacity requiredTail : Nat) : Nat :=
  let effectiveMax := max initialCapacity maxSegmentCapacity
  if requiredTail > effectiveMax then
    match alignUpPow2Checked requiredTail kAdHocAlign with
    | some aligned => aligned
    | none => requiredTail
  else
    let cap0 := max initialCapacity 16
    let cap1 :=
      if currentCapacity > 0 then
        let doubled :=
          if currentCapacity ≤ effectiveMax / 2 then currentCapacity * 2 else effectiveMax
        max cap0 (min doubled effectiveMax)
      else
        cap0
    let cap2 := doubleCapLoop requiredTail effectiveMax 64 cap1
    min (max cap2 requiredTail) effectiveMax

theorem computeNextRingSegmentCapacity_ge_tail
    (currentCapacity initialCapacity maxSegmentCapacity requiredTail : Nat) :
    requiredTail ≤
      computeNextRingSegmentCapacity currentCapacity initialCapacity maxSegmentCapacity requiredTail := by
  unfold computeNextRingSegmentCapacity
  dsimp only
  split
  · cases h : alignUpPow2Checked requiredTail kAdHocAlign with
    | none => exact Nat.le_refl _
    | some aligned => exact alignUpPow2Checked_ge h
  · rename_i hle
    have : requiredTail ≤ max initialCapacity maxSegmentCapacity := Nat.le_of_not_gt hle
    omega

theorem computeNextRingSegmentCapacity_le_cap
    (currentCapacity initialCapacity maxSegmentCapacity requiredTail : Nat)
    (hfit : requiredTail ≤ max initialCapacity maxSegmentCapacity) :
    computeNextRingSegmentCapacity currentCapacity initialCapacity maxSegmentCapacity requiredTail ≤
      max initialCapacity maxSegmentCapacity := by
  unfold computeNextRingSegmentCapacity
  dsimp only
  have hnot : ¬(requiredTail > max initialCapacity maxSegmentCapacity) := by omega
  simp only [hnot, ↓reduceIte]
  exact Nat.min_le_right _ _

/-- O(1) loop-free 6-step binary-doubling equivalent of `computeNextRingSegmentCapacity`
for C++23 direct extraction via `dxmt9_cpp_fn%`. -/
def computeNextRingSegmentCapacityFlat
    (currentCapacity initialCapacity maxSegmentCapacity requiredTail : Nat) : Nat :=
  let effectiveMax := max initialCapacity maxSegmentCapacity
  if requiredTail > effectiveMax then
    if requiredTail > u64Max - 65535 then
      requiredTail
    else
      ((requiredTail + 65535) / 65536) * 65536
  else
    let cap0 := max initialCapacity 16
    let cap1 :=
      if currentCapacity > 0 then
        let doubled :=
          if currentCapacity ≤ effectiveMax / 2 then currentCapacity * 2 else effectiveMax
        max cap0 (min doubled effectiveMax)
      else
        cap0
    let cap2 :=
      if cap1 < requiredTail && cap1 < effectiveMax then
        let target := requiredTail - 1
        let c1 := if cap1 ≤ target / 4294967296 then cap1 * 4294967296 else cap1
        let c2 := if c1 ≤ target / 65536 then c1 * 65536 else c1
        let c3 := if c2 ≤ target / 256 then c2 * 256 else c2
        let c4 := if c3 ≤ target / 16 then c3 * 16 else c3
        let c5 := if c4 ≤ target / 4 then c4 * 4 else c4
        let c6 := if c5 ≤ target / 2 then c5 * 2 else c5
        if c6 ≤ effectiveMax / 2 then c6 * 2 else effectiveMax
      else
        cap1
    min (max cap2 requiredTail) effectiveMax

private theorem doubleCapLoop_ge (requiredTail effectiveMax fuel c : Nat)
    (h : requiredTail ≤ c ∨ effectiveMax ≤ c) :
    doubleCapLoop requiredTail effectiveMax fuel c = c := by
  cases fuel with
  | zero => rfl
  | succ f =>
    unfold doubleCapLoop
    have hcond : (c < requiredTail && c < effectiveMax) = false := by
      simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]
      omega
    rw [hcond]
    rfl

private theorem doubleCapLoop_shift (requiredTail effectiveMax : Nat)
    (hfit : requiredTail ≤ effectiveMax) :
    ∀ (k fuel c : Nat), c * 2 ^ k < requiredTail →
      doubleCapLoop requiredTail effectiveMax (fuel + k) c =
        doubleCapLoop requiredTail effectiveMax fuel (c * 2 ^ k)
  | 0, fuel, c, _ => by simp
  | k + 1, fuel, c, hlt => by
    have hpow : c * 2 ^ (k + 1) = (c * 2) * 2 ^ k := by
      rw [Nat.pow_succ, Nat.mul_comm (2 ^ k) 2, ← Nat.mul_assoc]
    have hstepLt : c < requiredTail := by
      have : 1 ≤ 2 ^ (k + 1) := Nat.one_le_pow _ _ (by omega)
      have : c ≤ c * 2 ^ (k + 1) := Nat.le_mul_of_pos_right c this
      omega
    have hmaxLt : c < effectiveMax := by omega
    have hhalf : c ≤ effectiveMax / 2 := by
      have h2le : 2 ≤ 2 ^ (k + 1) := by
        rw [Nat.pow_succ]
        have := Nat.one_le_pow k 2 (by omega)
        omega
      have : c * 2 ≤ c * 2 ^ (k + 1) := Nat.mul_le_mul_left c h2le
      omega
    have hf : fuel + (k + 1) = (fuel + k) + 1 := by omega
    have hstep : doubleCapLoop requiredTail effectiveMax ((fuel + k) + 1) c =
        doubleCapLoop requiredTail effectiveMax (fuel + k) (c * 2) := by
      change (if (c < requiredTail && c < effectiveMax) = true then
        let next := if c ≤ effectiveMax / 2 then c * 2 else effectiveMax
        doubleCapLoop requiredTail effectiveMax (fuel + k) next else c) = _
      have hcond : (c < requiredTail && c < effectiveMax) = true := by
        simp [hstepLt, hmaxLt]
      simp [hcond, hhalf]
    rw [hf, hstep, hpow]
    exact doubleCapLoop_shift requiredTail effectiveMax hfit k fuel (c * 2)
      (by rw [← hpow]; exact hlt)

private theorem doubleCapStep_bounds (target c k : Nat) (hct : c ≤ target)
    (hhi : target < c * (2 ^ k * 2 ^ k)) :
    let d := 2 ^ k
    let c' := if c ≤ target / d then c * d else c
    c' ≤ target ∧ target < c' * d := by
  dsimp only
  have hdPos : 0 < 2 ^ k := Nat.lt_of_lt_of_le (by omega : 0 < 1) (Nat.one_le_pow k 2 (by omega))
  by_cases h : c ≤ target / 2 ^ k
  · simp only [h, ↓reduceIte]
    have hmul : c * 2 ^ k ≤ target := by
      have h1 := Nat.mul_le_mul_right (2 ^ k) h
      have h2 := Nat.div_mul_le_self target (2 ^ k)
      omega
    exact ⟨hmul, by rw [Nat.mul_assoc]; exact hhi⟩
  · simp only [h, ↓reduceIte]
    have hgt : target / 2 ^ k + 1 ≤ c := by omega
    have hmul : (target / 2 ^ k + 1) * 2 ^ k ≤ c * 2 ^ k := Nat.mul_le_mul_right _ hgt
    have hdiv := Nat.div_add_mod target (2 ^ k)
    have hmod : target % 2 ^ k < 2 ^ k := Nat.mod_lt _ hdPos
    refine ⟨hct, ?_⟩
    rw [Nat.add_mul, Nat.one_mul, Nat.mul_comm (target / 2 ^ k) (2 ^ k)] at hmul
    omega

theorem computeNextRingSegmentCapacityFlat_eq
    (currentCapacity initialCapacity maxSegmentCapacity requiredTail : Nat)
    (hTailU64 : requiredTail ≤ u64Max) :
    computeNextRingSegmentCapacityFlat currentCapacity initialCapacity maxSegmentCapacity requiredTail =
      computeNextRingSegmentCapacity currentCapacity initialCapacity maxSegmentCapacity requiredTail := by
  unfold computeNextRingSegmentCapacityFlat computeNextRingSegmentCapacity
  dsimp only
  by_cases hover : requiredTail > max initialCapacity maxSegmentCapacity
  · simp only [hover, ↓reduceIte]
    unfold alignUpPow2Checked kAdHocAlign
    have hpow : isPow2 65536 = true := by decide
    simp only [hpow, Bool.not_true, Bool.false_eq_true, ↓reduceIte]
    split <;> rfl
  · simp only [hover, ↓reduceIte]
    have hfit : requiredTail ≤ max initialCapacity maxSegmentCapacity := Nat.le_of_not_gt hover
    let effMax := max initialCapacity maxSegmentCapacity
    let cap0 := max initialCapacity 16
    let cap1 :=
      if currentCapacity > 0 then
        let doubled :=
          if currentCapacity ≤ effMax / 2 then currentCapacity * 2 else effMax
        max cap0 (min doubled effMax)
      else
        cap0
    have hcap1Ge : 16 ≤ cap1 := by
      dsimp only [cap1, cap0]
      split <;> omega
    change min (max (if cap1 < requiredTail && cap1 < effMax then _ else cap1) requiredTail) effMax =
      min (max (doubleCapLoop requiredTail effMax 64 cap1) requiredTail) effMax
    by_cases hloop : cap1 < requiredTail ∧ cap1 < effMax
    · have hcond : (cap1 < requiredTail && cap1 < effMax) = true := by simp [hloop]
      rw [hcond]
      simp only [↓reduceIte]
      let target := requiredTail - 1
      have hcap1LeT : cap1 ≤ target := by omega
      have hTlt : target < cap1 * (2 ^ 32 * 2 ^ 32) := by
        have h2 : (2 ^ 32 * 2 ^ 32 : Nat) = 18446744073709551616 := by decide
        unfold u64Max at hTailU64
        omega
      let s1 := if cap1 ≤ target / 4294967296 then cap1 * 4294967296 else cap1
      let s2 := if s1 ≤ target / 65536 then s1 * 65536 else s1
      let s3 := if s2 ≤ target / 256 then s2 * 256 else s2
      let s4 := if s3 ≤ target / 16 then s3 * 16 else s3
      let s5 := if s4 ≤ target / 4 then s4 * 4 else s4
      let s6 := if s5 ≤ target / 2 then s5 * 2 else s5
      have hb1 : s1 ≤ target ∧ target < s1 * (2 ^ 16 * 2 ^ 16) := by
        have hb := doubleCapStep_bounds target cap1 32 hcap1LeT hTlt
        simpa [s1, show (2 ^ 32 : Nat) = 4294967296 by decide,
               show (2 ^ 16 * 2 ^ 16 : Nat) = 2 ^ 32 by decide] using hb
      have hb2 : s2 ≤ target ∧ target < s2 * (2 ^ 8 * 2 ^ 8) := by
        have hb := doubleCapStep_bounds target s1 16 hb1.1 hb1.2
        simpa [s2, show (2 ^ 16 : Nat) = 65536 by decide,
               show (2 ^ 8 * 2 ^ 8 : Nat) = 2 ^ 16 by decide] using hb
      have hb3 : s3 ≤ target ∧ target < s3 * (2 ^ 4 * 2 ^ 4) := by
        have hb := doubleCapStep_bounds target s2 8 hb2.1 hb2.2
        simpa [s3, show (2 ^ 8 : Nat) = 256 by decide,
               show (2 ^ 4 * 2 ^ 4 : Nat) = 2 ^ 8 by decide] using hb
      have hb4 : s4 ≤ target ∧ target < s4 * (2 ^ 2 * 2 ^ 2) := by
        have hb := doubleCapStep_bounds target s3 4 hb3.1 hb3.2
        simpa [s4, show (2 ^ 4 : Nat) = 16 by decide,
               show (2 ^ 2 * 2 ^ 2 : Nat) = 2 ^ 4 by decide] using hb
      have hb5 : s5 ≤ target ∧ target < s5 * (2 ^ 1 * 2 ^ 1) := by
        have hb := doubleCapStep_bounds target s4 2 hb4.1 hb4.2
        simpa [s5, show (2 ^ 2 : Nat) = 4 by decide,
               show (2 ^ 1 * 2 ^ 1 : Nat) = 2 ^ 2 by decide] using hb
      have hb6 : s6 ≤ target ∧ target < s6 * 2 := by
        have hb := doubleCapStep_bounds target s5 1 hb5.1 hb5.2
        simpa [s6] using hb
      let k1 := if cap1 ≤ target / 4294967296 then 32 else 0
      let k2 := if s1 ≤ target / 65536 then 16 else 0
      let k3 := if s2 ≤ target / 256 then 8 else 0
      let k4 := if s3 ≤ target / 16 then 4 else 0
      let k5 := if s4 ≤ target / 4 then 2 else 0
      let k6 := if s5 ≤ target / 2 then 1 else 0
      have hs1 : s1 = cap1 * 2 ^ k1 := by
        dsimp only [s1, k1]; split <;> simp
      have hs2 : s2 = s1 * 2 ^ k2 := by
        dsimp only [s2, k2]; split <;> simp
      have hs3 : s3 = s2 * 2 ^ k3 := by
        dsimp only [s3, k3]; split <;> simp
      have hs4 : s4 = s3 * 2 ^ k4 := by
        dsimp only [s4, k4]; split <;> simp
      have hs5 : s5 = s4 * 2 ^ k5 := by
        dsimp only [s5, k5]; split <;> simp
      have hs6 : s6 = s5 * 2 ^ k6 := by
        dsimp only [s6, k6]; split <;> simp
      have hkSum : k1 + k2 + k3 + k4 + k5 + k6 ≤ 63 := by
        dsimp only [k1, k2, k3, k4, k5, k6]
        split <;> split <;> split <;> split <;> split <;> split <;> omega
      let rem := 64 - (k1 + k2 + k3 + k4 + k5 + k6)
      have hremPos : 1 ≤ rem := by omega
      have hfuel : 64 = (((((rem + k6) + k5) + k4) + k3) + k2) + k1 := by omega
      have hloopEq : doubleCapLoop requiredTail effMax 64 cap1 =
          doubleCapLoop requiredTail effMax rem s6 := by
        rw [hfuel]
        have hs1Lt : cap1 * 2 ^ k1 < requiredTail := by
          rw [← hs1]; have : s1 ≤ s2 := by dsimp only [s2]; split <;> omega
          have : s2 ≤ s3 := by dsimp only [s3]; split <;> omega
          have : s3 ≤ s4 := by dsimp only [s4]; split <;> omega
          have : s4 ≤ s5 := by dsimp only [s5]; split <;> omega
          have : s5 ≤ s6 := by dsimp only [s6]; split <;> omega
          omega
        have hs2Lt : s1 * 2 ^ k2 < requiredTail := by
          rw [← hs2]
          have : s2 ≤ s3 := by dsimp only [s3]; split <;> omega
          have : s3 ≤ s4 := by dsimp only [s4]; split <;> omega
          have : s4 ≤ s5 := by dsimp only [s5]; split <;> omega
          have : s5 ≤ s6 := by dsimp only [s6]; split <;> omega
          omega
        have hs3Lt : s2 * 2 ^ k3 < requiredTail := by
          rw [← hs3]
          have : s3 ≤ s4 := by dsimp only [s4]; split <;> omega
          have : s4 ≤ s5 := by dsimp only [s5]; split <;> omega
          have : s5 ≤ s6 := by dsimp only [s6]; split <;> omega
          omega
        have hs4Lt : s3 * 2 ^ k4 < requiredTail := by
          rw [← hs4]
          have : s4 ≤ s5 := by dsimp only [s5]; split <;> omega
          have : s5 ≤ s6 := by dsimp only [s6]; split <;> omega
          omega
        have hs5Lt : s4 * 2 ^ k5 < requiredTail := by
          rw [← hs5]; have : s5 ≤ s6 := by dsimp only [s6]; split <;> omega
          omega
        have hs6Lt : s5 * 2 ^ k6 < requiredTail := by rw [← hs6]; omega
        rw [doubleCapLoop_shift requiredTail effMax hfit k1 _ cap1 hs1Lt, ← hs1]
        rw [doubleCapLoop_shift requiredTail effMax hfit k2 _ s1 hs2Lt, ← hs2]
        rw [doubleCapLoop_shift requiredTail effMax hfit k3 _ s2 hs3Lt, ← hs3]
        rw [doubleCapLoop_shift requiredTail effMax hfit k4 _ s3 hs4Lt, ← hs4]
        rw [doubleCapLoop_shift requiredTail effMax hfit k5 _ s4 hs5Lt, ← hs5]
        rw [doubleCapLoop_shift requiredTail effMax hfit k6 _ s5 hs6Lt, ← hs6]
      have hfinal : doubleCapLoop requiredTail effMax rem s6 =
          (if s6 ≤ effMax / 2 then s6 * 2 else effMax) := by
        obtain ⟨r', hr'⟩ : ∃ r', rem = r' + 1 := ⟨rem - 1, by omega⟩
        rw [hr']
        unfold doubleCapLoop
        have hs6Cond : (s6 < requiredTail && s6 < effMax) = true := by
          simp only [Bool.and_eq_true, decide_eq_true_eq]; omega
        rw [hs6Cond]
        simp only [↓reduceIte]
        apply doubleCapLoop_ge
        split <;> omega
      have hres : doubleCapLoop requiredTail effMax 64 cap1 =
          (if s6 ≤ effMax / 2 then s6 * 2 else effMax) := by
        rw [hloopEq, hfinal]
      rw [hres]
    · have hcond : (cap1 < requiredTail && cap1 < effMax) = false := by
        simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]; omega
      rw [hcond]
      simp only [Bool.false_eq_true, ↓reduceIte]
      have hge := doubleCapLoop_ge requiredTail effMax 64 cap1 (by omega)
      rw [hge]

def shouldPoolCompletedRingSegment
    (segmentCapacity activeCapacity initialCapacity maxSegmentCapacity
     currentPoolSize maxPoolSize : Nat) : Bool :=
  if maxPoolSize == 0 || currentPoolSize ≥ maxPoolSize then
    false
  else
    let effectiveMax := max initialCapacity maxSegmentCapacity
    if segmentCapacity < initialCapacity || segmentCapacity > effectiveMax then
      false
    else
      let activeRegularCap := min activeCapacity effectiveMax
      if activeRegularCap > initialCapacity && segmentCapacity < activeRegularCap then
        false
      else
        true

theorem shouldPoolCompletedRingSegment_oversized_false
    (segmentCapacity activeCapacity initialCapacity maxSegmentCapacity
     currentPoolSize maxPoolSize : Nat)
    (hover : segmentCapacity > max initialCapacity maxSegmentCapacity) :
    shouldPoolCompletedRingSegment segmentCapacity activeCapacity initialCapacity
      maxSegmentCapacity currentPoolSize maxPoolSize = false := by
  unfold shouldPoolCompletedRingSegment
  split
  · rfl
  · dsimp only
    have hcond : (segmentCapacity < initialCapacity ||
        segmentCapacity > max initialCapacity maxSegmentCapacity) = true := by
      simp [hover]
    rw [hcond]
    rfl

theorem shouldPoolCompletedRingSegment_full_pool_false
    (segmentCapacity activeCapacity initialCapacity maxSegmentCapacity
     currentPoolSize maxPoolSize : Nat)
    (hfull : currentPoolSize ≥ maxPoolSize) :
    shouldPoolCompletedRingSegment segmentCapacity activeCapacity initialCapacity
      maxSegmentCapacity currentPoolSize maxPoolSize = false := by
  unfold shouldPoolCompletedRingSegment
  have hcond : (maxPoolSize == 0 || currentPoolSize ≥ maxPoolSize) = true := by
    simp [hfull]
  rw [hcond]
  rfl

def isPooledSegmentExpired (completedSeq retiredSeq idleTtlSeqs : Nat) : Bool :=
  completedSeq > retiredSeq && (completedSeq - retiredSeq) > idleTtlSeqs

theorem isPooledSegmentExpired_iff (completedSeq retiredSeq idleTtlSeqs : Nat) :
    isPooledSegmentExpired completedSeq retiredSeq idleTtlSeqs = true ↔
      completedSeq > retiredSeq ∧ completedSeq - retiredSeq > idleTtlSeqs := by
  unfold isPooledSegmentExpired
  simp

/-! ### `SharedBumpRingState::noteReusedSlice` (Bounded 8-Span Merge) -/

def spanGap (off end_ : Nat) (sp : BumpRingSpan) : Nat :=
  if end_ < sp.lo then sp.lo - end_
  else if off > sp.hi then off - sp.hi
  else 0

/-- Find the first bucket with `gap ≤ kMergeGap`, or otherwise track the closest-gap bucket. -/
def scanReusedBuckets (off end_ : Nat) :
    List BumpRingSpan → Nat → Option (Nat × Nat) → Option Nat × Option Nat
  | [], _, best => (none, best.map Prod.fst)
  | sp :: rest, idx, best =>
    let g := spanGap off end_ sp
    if g ≤ kMergeGap then
      (some idx, best.map Prod.fst)
    else
      let best' :=
        match best with
        | none => some (idx, g)
        | some (_, bg) => if g < bg then some (idx, g) else best
      scanReusedBuckets off end_ rest (idx + 1) best'

def mergeAt (off end_ : Nat) : List BumpRingSpan → Nat → List BumpRingSpan
  | [], _ => []
  | sp :: rest, 0 => { lo := min sp.lo off, hi := max sp.hi end_ } :: rest
  | sp :: rest, i + 1 => sp :: mergeAt off end_ rest i

def noteReusedSlice (spans : List BumpRingSpan) (capacity off bytes : Nat) :
    List BumpRingSpan :=
  if bytes == 0 || capacity == 0 then
    spans
  else
    let end_ := min (off + bytes) capacity
    if end_ ≤ off then
      spans
    else
      match scanReusedBuckets off end_ spans 0 none with
      | (some mergeIdx, _) => mergeAt off end_ spans mergeIdx
      | (none, bestOpt) =>
        if spans.length < kMaxReusedSpans then
          spans ++ [{ lo := off, hi := end_ }]
        else
          match bestOpt with
          | some bestIdx => mergeAt off end_ spans bestIdx
          | none => spans

theorem mergeAt_length (off end_ : Nat) (spans : List BumpRingSpan) (i : Nat) :
    (mergeAt off end_ spans i).length = spans.length := by
  induction spans generalizing i with
  | nil => simp [mergeAt]
  | cons sp rest ih =>
    cases i with
    | zero => simp [mergeAt]
    | succ i => simp [mergeAt, ih]

/-- `noteReusedSlice` never exceeds `kMaxReusedSpans` (= 8) buckets. -/
theorem noteReusedSlice_len_le {spans : List BumpRingSpan} {capacity off bytes : Nat}
    (hlen : spans.length ≤ kMaxReusedSpans) :
    (noteReusedSlice spans capacity off bytes).length ≤ kMaxReusedSpans := by
  unfold noteReusedSlice
  split
  · exact hlen
  · dsimp only
    split
    · exact hlen
    · cases hscan : scanReusedBuckets off (min (off + bytes) capacity) spans 0 none with
      | mk mOpt bOpt =>
        cases mOpt with
        | some mIdx =>
          rw [mergeAt_length]
          exact hlen
        | none =>
          dsimp only
          split
          · rename_i hlt
            simp only [List.length_append, List.length_singleton]
            omega
          · cases bOpt with
            | some bIdx =>
              rw [mergeAt_length]
              exact hlen
            | none => exact hlen

theorem scanReusedBuckets_bounds (off end_ : Nat) (spans : List BumpRingSpan)
    (idx : Nat) (best : Option (Nat × Nat))
    (hbest : ∀ p, best = some p → p.1 < idx) :
    let r := scanReusedBuckets off end_ spans idx best
    (∀ m, r.1 = some m → idx ≤ m ∧ m < idx + spans.length) ∧
    (∀ b, r.2 = some b → b < idx + spans.length) ∧
    (spans ≠ [] ∨ best ≠ none → r.1 ≠ none ∨ r.2 ≠ none) := by
  induction spans generalizing idx best with
  | nil =>
    simp only [scanReusedBuckets, List.length_nil, Nat.add_zero]
    refine ⟨(fun _ h => by cases h), (fun b hb => ?_), (fun hne => ?_)⟩
    · cases best with
      | none => simp at hb
      | some p =>
        simp only [Option.map_some, Option.some.injEq] at hb
        subst hb
        exact hbest p rfl
    · cases hne with
      | inl h => exact absurd rfl h
      | inr h =>
        cases best with
        | none => exact absurd rfl h
        | some p => right; simp
  | cons sp rest ih =>
    simp only [scanReusedBuckets, List.length_cons]
    split
    · refine ⟨fun m hm => ?_, fun b hb => ?_, fun _ => Or.inl (by simp)⟩
      · injection hm with heq
        subst heq
        omega
      · cases best with
        | none => simp at hb
        | some p =>
          simp only [Option.map_some, Option.some.injEq] at hb
          subst hb
          have := hbest p rfl
          omega
    · let g := spanGap off end_ sp
      let best' :=
        match best with
        | none => some (idx, g)
        | some (_, bg) => if g < bg then some (idx, g) else best
      have hbest' : ∀ p, best' = some p → p.1 < idx + 1 := by
        intro p hp
        dsimp only [best'] at hp
        cases hb : best with
        | none =>
          rw [hb] at hp
          dsimp only at hp
          injection hp with heq
          subst heq
          omega
        | some q =>
          rw [hb] at hp
          dsimp only at hp
          split at hp
          · injection hp with heq
            subst heq
            omega
          · have := hbest q hb
            injection hp with heq
            subst heq
            omega
      have hne' : rest ≠ [] ∨ best' ≠ none := by
        right
        dsimp only [best']
        cases hb : best with
        | none => simp
        | some q =>
          dsimp only
          split <;> simp
      have hih := ih (idx + 1) best' hbest'
      refine ⟨fun m hm => ?_, fun b hb => ?_, fun _ => hih.2.2 hne'⟩
      · have := hih.1 m hm
        omega
      · have := hih.2.1 b hb
        omega

def byteCovered (p : Nat) (spans : List BumpRingSpan) : Prop :=
  ∃ sp ∈ spans, sp.lo ≤ p ∧ p < sp.hi

theorem mergeAt_preserves_old {off end_ p : Nat} {spans : List BumpRingSpan} {i : Nat}
    (h : byteCovered p spans) : byteCovered p (mergeAt off end_ spans i) := by
  induction spans generalizing i with
  | nil =>
    rcases h with ⟨_, hmem, _⟩
    cases hmem
  | cons sp rest ih =>
    rcases h with ⟨sp0, hmem0, hlo, hhi⟩
    cases i with
    | zero =>
      rcases List.mem_cons.mp hmem0 with hEqSp | hmemRest
      · subst hEqSp
        exact ⟨{ lo := min sp0.lo off, hi := max sp0.hi end_ }, List.mem_cons_self,
          by dsimp only; omega, by dsimp only; omega⟩
      · exact ⟨sp0, List.mem_cons_of_mem _ hmemRest, hlo, hhi⟩
    | succ i =>
      rcases List.mem_cons.mp hmem0 with hEqSp | hmemRest
      · subst hEqSp
        exact ⟨sp0, List.mem_cons_self, hlo, hhi⟩
      · rcases ih ⟨sp0, hmemRest, hlo, hhi⟩ with ⟨sp1, hmem1, hlo1, hhi1⟩
        exact ⟨sp1, List.mem_cons_of_mem _ hmem1, hlo1, hhi1⟩

theorem mergeAt_covers_new {off end_ p : Nat} {spans : List BumpRingSpan} {i : Nat}
    (hi : i < spans.length) (hp : off ≤ p ∧ p < end_) :
    byteCovered p (mergeAt off end_ spans i) := by
  induction spans generalizing i with
  | nil => simp at hi
  | cons sp rest ih =>
    cases i with
    | zero =>
      exact ⟨{ lo := min sp.lo off, hi := max sp.hi end_ }, List.mem_cons_self,
        by dsimp only; omega, by dsimp only; omega⟩
    | succ i =>
      simp only [List.length_cons] at hi
      have hi' : i < rest.length := by omega
      rcases ih hi' with ⟨sp1, hmem1, hlo1, hhi1⟩
      exact ⟨sp1, List.mem_cons_of_mem _ hmem1, hlo1, hhi1⟩

/-- Every previously covered byte remains covered after `noteReusedSlice`. -/
theorem noteReusedSlice_preserves_old {spans : List BumpRingSpan} {capacity off bytes p : Nat}
    (h : byteCovered p spans) :
    byteCovered p (noteReusedSlice spans capacity off bytes) := by
  unfold noteReusedSlice
  split
  · exact h
  · dsimp only
    split
    · exact h
    · cases hscan : scanReusedBuckets off (min (off + bytes) capacity) spans 0 none with
      | mk mOpt bOpt =>
        cases mOpt with
        | some mIdx =>
          exact mergeAt_preserves_old h
        | none =>
          dsimp only
          split
          · rcases h with ⟨sp, hmem, hlo, hhi⟩
            exact ⟨sp, List.mem_append_left _ hmem, hlo, hhi⟩
          · cases bOpt with
            | some bIdx =>
              exact mergeAt_preserves_old h
            | none => exact h

/-- Every byte in the clamped new reused slice `[off, min (off + bytes) capacity)` is covered
after `noteReusedSlice`. -/
theorem noteReusedSlice_covers_new {spans : List BumpRingSpan} {capacity off bytes p : Nat}
    (hbytes : bytes > 0) (hcap : capacity > 0)
    (hp : off ≤ p ∧ p < min (off + bytes) capacity) :
    byteCovered p (noteReusedSlice spans capacity off bytes) := by
  unfold noteReusedSlice
  have hzero : (bytes == 0 || capacity == 0) = false := by
    simp only [Bool.or_eq_false_iff, beq_eq_false_iff_ne]
    omega
  rw [hzero]
  simp only [Bool.false_eq_true, ↓reduceIte]
  have hle : ¬(min (off + bytes) capacity ≤ off) := by omega
  simp only [hle, ↓reduceIte]
  have hbnd := scanReusedBuckets_bounds off (min (off + bytes) capacity) spans 0 none
    (fun _ h => by cases h)
  cases hscan : scanReusedBuckets off (min (off + bytes) capacity) spans 0 none with
  | mk mOpt bOpt =>
    rw [hscan] at hbnd
    cases mOpt with
    | some mIdx =>
      have hm : mIdx < spans.length := by
        have := hbnd.1 mIdx rfl
        omega
      exact mergeAt_covers_new hm hp
    | none =>
      dsimp only
      split
      · exact ⟨{ lo := off, hi := min (off + bytes) capacity },
          List.mem_append_right _ List.mem_cons_self, hp.1, hp.2⟩
      · rename_i hge
        have hne : spans ≠ [] := by
          intro hempty
          subst hempty
          simp [kMaxReusedSpans] at hge
        have hsome := hbnd.2.2 (Or.inl hne)
        cases bOpt with
        | none =>
          simp at hsome
        | some bIdx =>
          have hb : bIdx < spans.length := by
            have := hbnd.2.1 bIdx rfl
            omega
          exact mergeAt_covers_new hb hp

/-- Flat scalar overlap predicate for C++23 `dxmt9_bump_ring_policy.hpp` extraction. -/
def spanOverlapsFlat (cand payloadBytes lo hi : Nat) : Bool :=
  lo < hi && cand < hi && cand + payloadBytes > lo

theorem spanOverlapsFlat_eq_spanOverlaps (cand payloadBytes : Nat) (sp : BumpRingSpan) :
    spanOverlapsFlat cand payloadBytes sp.lo sp.hi = spanOverlaps cand payloadBytes sp := by
  rfl

end Dxmt9Rings.BumpRingPolicy
