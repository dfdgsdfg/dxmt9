namespace Dxmt9Rings.RenameRing

/-!
# Dynamic Buffer Rename & Packed Direct Ring (R-VERIF-10.7)

Pure Lean 4 formalization of `src/dxmt9/resources/dxmt9_buffer_rename_ring.hpp`:
- `selectDiscardRenameSlot`
- `canCoalesceStagedRange`
- `requiresChunkSealBeforeStagedLock`
- `computePackedDirectRingLayout`
- `planDirectRing`
- `computeRenameRingTrimCount`
- `shouldUseManagedPartialGpuPatch`
-/

def kPackedDirectRingSubAlign : Nat := 256
def kPackedDirectRingPageBytes : Nat := 16384
def kDirectRingMaxSlabs : Nat := 32
def kDirectRingGlobalVaBudgetBytes : Nat := 160 * 1024 * 1024
def kDirectRingLowPressureUsedLimitBytes : Nat := 32 * 1024 * 1024
def kDirectRingModerateAvailFloorBytes : Nat := 32 * 1024 * 1024
def kDirectRingHighAvailFloorBytes : Nat := 16 * 1024 * 1024
def kDirectRingMaxSize : Nat := 4 * 1024 * 1024
def kRenameRingKeepMinSlots : Nat := 4
def kRenameRingTrimTtlSeqs : Nat := 300
def kManagedPartialPatchMinBufferBytes : Nat := 64 * 1024
def kManagedPartialPatchMaxFractionDenom : Nat := 8
def kManagedPartialPatchOverlayMaxBytes : Nat := 8 * 1024 * 1024
def kManagedPartialPatchOverlayMaxEntries : Nat := 64

inductive BufferBackingSelection where
  | activeIdle
  | reusedIdle
  | fresh
  deriving Repr, DecidableEq, BEq

def BufferBackingSelection.toNat : BufferBackingSelection → Nat
  | .activeIdle => 0
  | .reusedIdle => 1
  | .fresh => 2

structure RenameSlotMeta where
  lastUsedSeqId : Nat
  replayResident : Bool
  deriving Repr, DecidableEq, BEq

structure RenameSlotChoice where
  selection : BufferBackingSelection
  slotIndex : Nat
  deriving Repr, DecidableEq, BEq

def isSlotReusable (slotMeta : RenameSlotMeta) (completedSeqId : Nat) : Bool :=
  slotMeta.lastUsedSeqId ≤ completedSeqId && !slotMeta.replayResident

def findReusedIdleAux (slots : Array RenameSlotMeta) (activeIndex completedSeqId : Nat) :
    Nat → Option Nat
  | 0 => none
  | rem + 1 =>
    let i := slots.size - (rem + 1)
    if h : i < slots.size then
      if i != activeIndex && isSlotReusable slots[i] completedSeqId then
        some i
      else
        findReusedIdleAux slots activeIndex completedSeqId rem
    else
      none

def selectDiscardRenameSlot (slots : Array RenameSlotMeta)
    (activeIndex completedSeqId : Nat) : RenameSlotChoice :=
  if h : activeIndex < slots.size then
    if isSlotReusable slots[activeIndex] completedSeqId then
      { selection := .activeIdle, slotIndex := activeIndex }
    else
      match findReusedIdleAux slots activeIndex completedSeqId slots.size with
      | some idx => { selection := .reusedIdle, slotIndex := idx }
      | none => { selection := .fresh, slotIndex := slots.size }
  else
    match findReusedIdleAux slots activeIndex completedSeqId slots.size with
    | some idx => { selection := .reusedIdle, slotIndex := idx }
    | none => { selection := .fresh, slotIndex := slots.size }

theorem findReusedIdleAux_some {slots : Array RenameSlotMeta}
    {activeIndex completedSeqId rem idx : Nat}
    (h : findReusedIdleAux slots activeIndex completedSeqId rem = some idx) :
    ∃ (hlt : idx < slots.size), idx ≠ activeIndex ∧ isSlotReusable slots[idx] completedSeqId = true := by
  induction rem with
  | zero => simp [findReusedIdleAux] at h
  | succ rem ih =>
    unfold findReusedIdleAux at h
    dsimp only at h
    split at h
    · rename_i hlt
      split at h
      · rename_i hcond
        injection h with heq
        subst heq
        simp only [Bool.and_eq_true, bne_iff_ne] at hcond
        exact ⟨hlt, hcond.1, hcond.2⟩
      · exact ih h
    · cases h

theorem findReusedIdleAux_none {slots : Array RenameSlotMeta}
    {activeIndex completedSeqId rem : Nat}
    (h : findReusedIdleAux slots activeIndex completedSeqId rem = none)
    (hrem : rem ≤ slots.size) :
    ∀ (j : Nat) (hj : j < slots.size), slots.size - rem ≤ j →
      j ≠ activeIndex → isSlotReusable slots[j] completedSeqId = false := by
  induction rem with
  | zero =>
    intro j hj hge _
    omega
  | succ rem ih =>
    intro j hj hge hne
    unfold findReusedIdleAux at h
    dsimp only at h
    have hi : slots.size - (rem + 1) < slots.size := by omega
    simp only [hi, ↓reduceDIte] at h
    split at h
    · cases h
    · rename_i hnot
      by_cases hjeq : j = slots.size - (rem + 1)
      · subst hjeq
        simp only [Bool.and_eq_true, bne_iff_ne, not_and] at hnot
        cases hre : isSlotReusable slots[slots.size - (rem + 1)] completedSeqId
        · rfl
        · exact absurd hre (hnot hne)
      · exact ih h (by omega) j hj (by omega) hne

/-- Safety of `selectDiscardRenameSlot`: any returned existing slot is idle
(`lastUsedSeqId ≤ completedSeqId`) and non-replay-resident; `fresh` returns `slots.size`. -/
theorem selectDiscardRenameSlot_safe (slots : Array RenameSlotMeta)
    (activeIndex completedSeqId : Nat) :
    let choice := selectDiscardRenameSlot slots activeIndex completedSeqId
    match choice.selection with
    | .activeIdle =>
      ∃ (hlt : choice.slotIndex < slots.size),
        choice.slotIndex = activeIndex ∧
        slots[choice.slotIndex].lastUsedSeqId ≤ completedSeqId ∧
        slots[choice.slotIndex].replayResident = false
    | .reusedIdle =>
      ∃ (hlt : choice.slotIndex < slots.size),
        choice.slotIndex ≠ activeIndex ∧
        slots[choice.slotIndex].lastUsedSeqId ≤ completedSeqId ∧
        slots[choice.slotIndex].replayResident = false
    | .fresh =>
      choice.slotIndex = slots.size ∧
      ∀ (j : Nat) (hj : j < slots.size),
        slots[j].lastUsedSeqId > completedSeqId ∨ slots[j].replayResident = true := by
  unfold selectDiscardRenameSlot
  dsimp only
  by_cases hact : activeIndex < slots.size
  · simp only [hact, ↓reduceDIte]
    by_cases hre : isSlotReusable slots[activeIndex] completedSeqId = true
    · simp only [hre, ↓reduceIte]
      unfold isSlotReusable at hre
      simp only [Bool.and_eq_true, decide_eq_true_eq, Bool.not_eq_true'] at hre
      exact ⟨hact, trivial, hre.1, hre.2⟩
    · simp only [hre, Bool.false_eq_true, ↓reduceIte]
      cases hfind : findReusedIdleAux slots activeIndex completedSeqId slots.size with
      | some idx =>
        rcases findReusedIdleAux_some hfind with ⟨hlt, hne, hru⟩
        unfold isSlotReusable at hru
        simp only [Bool.and_eq_true, decide_eq_true_eq, Bool.not_eq_true'] at hru
        exact ⟨hlt, hne, hru.1, hru.2⟩
      | none =>
        refine ⟨rfl, fun j hj => ?_⟩
        by_cases hjeq : j = activeIndex
        · subst hjeq
          have hfalse : isSlotReusable slots[j] completedSeqId = false := by
            cases hval : isSlotReusable slots[j] completedSeqId <;> simp_all
          unfold isSlotReusable at hfalse
          simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not, Nat.not_le,
            Bool.not_eq_false'] at hfalse
          exact hfalse
        · have hfalse := findReusedIdleAux_none hfind (Nat.le_refl _) j hj (by omega) hjeq
          unfold isSlotReusable at hfalse
          simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not, Nat.not_le,
            Bool.not_eq_false'] at hfalse
          exact hfalse
  · simp only [hact, ↓reduceDIte]
    cases hfind : findReusedIdleAux slots activeIndex completedSeqId slots.size with
    | some idx =>
      rcases findReusedIdleAux_some hfind with ⟨hlt, hne, hru⟩
      unfold isSlotReusable at hru
      simp only [Bool.and_eq_true, decide_eq_true_eq, Bool.not_eq_true'] at hru
      exact ⟨hlt, hne, hru.1, hru.2⟩
    | none =>
      refine ⟨rfl, fun j hj => ?_⟩
      have hne : j ≠ activeIndex := by omega
      have hfalse := findReusedIdleAux_none hfind (Nat.le_refl _) j hj (by omega) hne
      unfold isSlotReusable at hfalse
      simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not, Nat.not_le,
        Bool.not_eq_false'] at hfalse
      exact hfalse

/-! ### Staged Range Coalescing & Chunk Seal -/

/-- Exact 32-bit wrap-aware match of `canCoalesceStagedRange` (using `UInt32` for 32-bit offsets). -/
def canCoalesceStagedRange
    (prevObj : UInt64) (prevGen prevDstOff prevSrcOff prevSize _prevFlags : UInt32)
    (nextObj : UInt64) (nextGen nextDstOff nextSrcOff nextFlags : UInt32) : Bool :=
  if (nextFlags &&& 1) != 0 then
    false
  else
    prevObj == nextObj && prevGen == nextGen &&
    (prevDstOff + prevSize) == nextDstOff &&
    (prevSrcOff + prevSize) == nextSrcOff

/-- Parameter-tight extraction variant (omitting unused `_prevFlags`) to satisfy `-Werror,-Wunused-parameter`. -/
def canCoalesceStagedRangeFlat
    (prevObj : UInt64) (prevGen prevDstOff prevSrcOff prevSize : UInt32)
    (nextObj : UInt64) (nextGen nextDstOff nextSrcOff nextFlags : UInt32) : Bool :=
  canCoalesceStagedRange prevObj prevGen prevDstOff prevSrcOff prevSize 0
    nextObj nextGen nextDstOff nextSrcOff nextFlags

theorem canCoalesceStagedRangeFlat_eq
    (prevObj : UInt64) (prevGen prevDstOff prevSrcOff prevSize prevFlags : UInt32)
    (nextObj : UInt64) (nextGen nextDstOff nextSrcOff nextFlags : UInt32) :
    canCoalesceStagedRangeFlat prevObj prevGen prevDstOff prevSrcOff prevSize
      nextObj nextGen nextDstOff nextSrcOff nextFlags =
    canCoalesceStagedRange prevObj prevGen prevDstOff prevSrcOff prevSize prevFlags
      nextObj nextGen nextDstOff nextSrcOff nextFlags := rfl

theorem canCoalesceStagedRange_discard_false
    (prevObj : UInt64) (prevGen prevDstOff prevSrcOff prevSize prevFlags : UInt32)
    (nextObj : UInt64) (nextGen nextDstOff nextSrcOff nextFlags : UInt32)
    (hdisc : (nextFlags &&& 1) != 0) :
    canCoalesceStagedRange prevObj prevGen prevDstOff prevSrcOff prevSize prevFlags
      nextObj nextGen nextDstOff nextSrcOff nextFlags = false := by
  unfold canCoalesceStagedRange
  simp only [hdisc, ↓reduceIte]

def requiresChunkSealBeforeStagedLock (isDiscard referencedInPendingChunk : Bool) : Bool :=
  isDiscard && referencedInPendingChunk

theorem requiresChunkSeal_nooverwrite_false (referencedInPendingChunk : Bool) :
    requiresChunkSealBeforeStagedLock false referencedInPendingChunk = false := rfl

/-! ### Packed Direct Ring Layout & VA Budget Planner -/

structure PackedDirectRingLayout where
  packed : Bool
  subStride : Nat
  totalBackingBytes : Nat
  deriving Repr, DecidableEq, BEq

def alignUpConst (n align : Nat) : Nat :=
  ((n + align - 1) / align) * align

theorem alignUpConst_ge (n align : Nat) (hpos : 0 < align) : n ≤ alignUpConst n align := by
  unfold alignUpConst
  have hdiv := Nat.div_add_mod (n + align - 1) align
  have hmod := Nat.mod_lt (n + align - 1) hpos
  have hcomm : (n + align - 1) / align * align = align * ((n + align - 1) / align) :=
    Nat.mul_comm _ _
  omega

theorem alignUpConst_dvd (n align : Nat) : align ∣ alignUpConst n align :=
  ⟨(n + align - 1) / align, Nat.mul_comm _ _⟩

def computePackedDirectRingLayout (descSize requestedSlabs : Nat) : PackedDirectRingLayout :=
  if descSize == 0 || descSize > kPackedDirectRingPageBytes ||
     requestedSlabs < 2 || requestedSlabs > kDirectRingMaxSlabs then
    { packed := false, subStride := 0, totalBackingBytes := 0 }
  else
    let stride := alignUpConst descSize kPackedDirectRingSubAlign
    let bytes := stride * requestedSlabs
    { packed := true
    , subStride := stride
    , totalBackingBytes := alignUpConst bytes kPackedDirectRingPageBytes }

/-- Packed layout invariant: when packed, every slab `[i * subStride, i * subStride + descSize)`
is 256B-aligned, strictly disjoint from all other slabs, and fits inside the 16 KiB-aligned
`totalBackingBytes`. -/
theorem computePackedDirectRingLayout_valid {descSize requestedSlabs : Nat}
    (hp : (computePackedDirectRingLayout descSize requestedSlabs).packed = true) :
    let l := computePackedDirectRingLayout descSize requestedSlabs
    0 < descSize ∧ descSize ≤ l.subStride ∧
    kPackedDirectRingSubAlign ∣ l.subStride ∧
    kPackedDirectRingPageBytes ∣ l.totalBackingBytes ∧
    l.subStride * requestedSlabs ≤ l.totalBackingBytes ∧
    ∀ i j, i < j → j < requestedSlabs → i * l.subStride + descSize ≤ j * l.subStride := by
  unfold computePackedDirectRingLayout at hp ⊢
  split at hp
  · cases hp
  · rename_i hok
    have hcond : (descSize == 0 || descSize > kPackedDirectRingPageBytes ||
        requestedSlabs < 2 || requestedSlabs > kDirectRingMaxSlabs) = false := by
      cases hv : (descSize == 0 || descSize > kPackedDirectRingPageBytes ||
        requestedSlabs < 2 || requestedSlabs > kDirectRingMaxSlabs)
      · rfl
      · exact absurd hv hok
    simp only [hcond, Bool.false_eq_true, ↓reduceIte]
    simp only [Bool.or_eq_true, beq_iff_eq, decide_eq_true_eq, not_or] at hok
    have hge : descSize ≤ alignUpConst descSize kPackedDirectRingSubAlign :=
      alignUpConst_ge descSize kPackedDirectRingSubAlign (by decide)
    have hdvdSub : kPackedDirectRingSubAlign ∣ alignUpConst descSize kPackedDirectRingSubAlign :=
      alignUpConst_dvd descSize kPackedDirectRingSubAlign
    have hdvdPage : kPackedDirectRingPageBytes ∣
        alignUpConst (alignUpConst descSize kPackedDirectRingSubAlign * requestedSlabs)
          kPackedDirectRingPageBytes :=
      alignUpConst_dvd _ kPackedDirectRingPageBytes
    have htot : alignUpConst descSize kPackedDirectRingSubAlign * requestedSlabs ≤
        alignUpConst (alignUpConst descSize kPackedDirectRingSubAlign * requestedSlabs)
          kPackedDirectRingPageBytes :=
      alignUpConst_ge _ kPackedDirectRingPageBytes (by decide)
    refine ⟨by omega, hge, hdvdSub, hdvdPage, htot, fun i j hij _ => ?_⟩
    have hstep : (i + 1) * alignUpConst descSize kPackedDirectRingSubAlign ≤
        j * alignUpConst descSize kPackedDirectRingSubAlign :=
      Nat.mul_le_mul_right _ hij
    rw [Nat.add_mul, Nat.one_mul] at hstep
    omega

structure DirectRingPlan where
  slabs : Nat
  vaBytes : Nat
  packed : PackedDirectRingLayout
  deriving Repr, DecidableEq, BEq

def preferredDirectRingSlabs (size : Nat) : Nat :=
  if size ≤ 1024 * 1024 then kDirectRingMaxSlabs
  else if size ≤ 2 * 1024 * 1024 then 8
  else 4

theorem preferredDirectRingSlabs_bounds (size : Nat) :
    4 ≤ preferredDirectRingSlabs size ∧
    preferredDirectRingSlabs size ≤ kDirectRingMaxSlabs ∧
    (size ≤ kDirectRingMaxSize → size * preferredDirectRingSlabs size ≤ 32 * 1024 * 1024) := by
  unfold preferredDirectRingSlabs kDirectRingMaxSlabs kDirectRingMaxSize
  split
  · refine ⟨by omega, by omega, ?_⟩
    intro _; omega
  · split
    · refine ⟨by omega, by omega, ?_⟩
      intro _; omega
    · refine ⟨by omega, by omega, ?_⟩
      intro h; omega

def ringPlanBytes (packed : PackedDirectRingLayout) (aligned count : Nat) : Nat :=
  if packed.packed then packed.totalBackingBytes else aligned * count

def planDirectRingLoop (size aligned available : Nat) : Nat → DirectRingPlan
  | count =>
    if count < 2 then
      { slabs := 0, vaBytes := 0, packed := { packed := false, subStride := 0, totalBackingBytes := 0 } }
    else
      let packed := computePackedDirectRingLayout size count
      let bytes := ringPlanBytes packed aligned count
      if bytes ≤ available then
        { slabs := count, vaBytes := bytes, packed := packed }
      else
        planDirectRingLoop size aligned available (count - 1)

def planDirectRing (size available : Nat) : DirectRingPlan :=
  if size == 0 || size > kDirectRingMaxSize then
    { slabs := 0, vaBytes := 0, packed := { packed := false, subStride := 0, totalBackingBytes := 0 } }
  else
    let aligned := alignUpConst size kPackedDirectRingPageBytes
    planDirectRingLoop size aligned available (preferredDirectRingSlabs size)

theorem planDirectRingLoop_valid (size aligned available count : Nat) :
    let p := planDirectRingLoop size aligned available count
    p.vaBytes ≤ available ∧
    (p.slabs = 0 ∨ (2 ≤ p.slabs ∧ p.slabs ≤ count)) := by
  induction count with
  | zero =>
    simp [planDirectRingLoop]
  | succ c ih =>
    unfold planDirectRingLoop
    dsimp only
    split
    · exact ⟨Nat.zero_le _, Or.inl rfl⟩
    · rename_i hge2
      split
      · rename_i hle
        exact ⟨hle, Or.inr ⟨by dsimp only; omega, Nat.le_refl _⟩⟩
      · simp only [Nat.add_sub_cancel]
        rcases ih with ⟨hva, hslabs⟩
        refine ⟨hva, ?_⟩
        rcases hslabs with h0 | ⟨h2, hle⟩
        · exact Or.inl h0
        · exact Or.inr ⟨h2, by omega⟩

theorem planDirectRing_valid (size available : Nat) :
    let p := planDirectRing size available
    p.vaBytes ≤ available ∧
    (p.slabs = 0 ∨ (2 ≤ p.slabs ∧ p.slabs ≤ kDirectRingMaxSlabs)) := by
  unfold planDirectRing
  split
  · exact ⟨Nat.zero_le _, Or.inl rfl⟩
  · dsimp only
    have hpref : preferredDirectRingSlabs size ≤ kDirectRingMaxSlabs := by
      unfold preferredDirectRingSlabs kDirectRingMaxSlabs
      split
      · omega
      · split <;> omega
    rcases planDirectRingLoop_valid size (alignUpConst size kPackedDirectRingPageBytes)
      available (preferredDirectRingSlabs size) with ⟨hva, hslabs⟩
    refine ⟨hva, ?_⟩
    rcases hslabs with h0 | ⟨h2, hle⟩
    · exact Or.inl h0
    · exact Or.inr ⟨h2, Nat.le_trans hle hpref⟩

/-- Pressure-tiered per-buffer slab cap inside the global DirectRing VA budget.
    Low-pressure workloads (`used < 32 MiB` and `avail ≥ 32 MiB`, e.g. GT2/UT2003/X2)
    keep the full 32-slab ceiling; moderate/high/critical pressure steps down to
    16/8/4 slabs so dynamic-buffer-heavy titles (e.g. FFXI) do not exhaust the
    global budget and fall back to CPU copies. -/
def directRingPlanBytes (size count : Nat) : Nat :=
  let aligned := alignUpConst size kPackedDirectRingPageBytes
  ringPlanBytes (computePackedDirectRingLayout size count) aligned count

/-- Overflow-free post-allocation-aware pressure-tiered slab cap.
    Each tier checks that the resulting allocation stays within that tier's
    post-allocation ceiling:
    - 32 slabs (low pressure): `usedBytes + bytes32 ≤ 32 MiB` and remaining ≥ 32 MiB.
    - 16 slabs (moderate): remaining after allocation ≥ 32 MiB (`used + bytes16 ≤ budget - 32 MiB`).
    - 8 slabs (high): remaining after allocation ≥ 16 MiB (`used + bytes8 ≤ budget - 16 MiB`).
    - 4 slabs (critical): falls back to `4 → 3 → 2 → 0` inside remaining `avail`. -/
def directRingBudgetSlabCapForBytes (bytes32 bytes16 bytes8 usedBytes budgetBytes : Nat) : Nat :=
  let avail := if usedBytes ≤ budgetBytes then budgetBytes - usedBytes else 0
  if bytes32 ≤ avail &&
     usedBytes ≤ kDirectRingLowPressureUsedLimitBytes &&
     bytes32 ≤ kDirectRingLowPressureUsedLimitBytes - usedBytes &&
     avail - bytes32 ≥ kDirectRingModerateAvailFloorBytes then
    kDirectRingMaxSlabs
  else if bytes16 ≤ avail &&
          avail - bytes16 ≥ kDirectRingModerateAvailFloorBytes then
    16
  else if bytes8 ≤ avail &&
          avail - bytes8 ≥ kDirectRingHighAvailFloorBytes then
    8
  else
    4

def directRingBudgetSlabCapForSize (size usedBytes budgetBytes : Nat) : Nat :=
  let pref := preferredDirectRingSlabs size
  let b32 := directRingPlanBytes size (min pref kDirectRingMaxSlabs)
  let b16 := directRingPlanBytes size (min pref 16)
  let b8 := directRingPlanBytes size (min pref 8)
  directRingBudgetSlabCapForBytes b32 b16 b8 usedBytes budgetBytes

def planDirectRingWithBudget (size usedBytes budgetBytes : Nat) : DirectRingPlan :=
  if size == 0 || size > kDirectRingMaxSize then
    { slabs := 0, vaBytes := 0, packed := { packed := false, subStride := 0, totalBackingBytes := 0 } }
  else
    let avail := if usedBytes ≤ budgetBytes then budgetBytes - usedBytes else 0
    let aligned := alignUpConst size kPackedDirectRingPageBytes
    let cap := min (preferredDirectRingSlabs size) (directRingBudgetSlabCapForSize size usedBytes budgetBytes)
    planDirectRingLoop size aligned avail cap

private theorem planDirectRingLoop_exact (size aligned available count : Nat)
    (hge2 : 2 ≤ count)
    (hle : ringPlanBytes (computePackedDirectRingLayout size count) aligned count ≤ available) :
    planDirectRingLoop size aligned available count =
      { slabs := count
      , vaBytes := ringPlanBytes (computePackedDirectRingLayout size count) aligned count
      , packed := computePackedDirectRingLayout size count } := by
  unfold planDirectRingLoop
  have hnotlt : ¬ (count < 2) := by omega
  simp [hnotlt, hle]

private theorem ringPlanBytes_pos (size count : Nat) (hsz : 0 < size) (hcnt : 0 < count) :
    0 < directRingPlanBytes size count := by
  unfold directRingPlanBytes ringPlanBytes
  dsimp only
  split
  · rename_i hpacked
    have hvp := computePackedDirectRingLayout_valid hpacked
    have hsub : 0 < (computePackedDirectRingLayout size count).subStride := by
      have := hvp.2.1; omega
    have hmul : 0 < (computePackedDirectRingLayout size count).subStride * count :=
      Nat.mul_pos hsub hcnt
    have htot := hvp.2.2.2.2.1
    omega
  · have hal_pos : 0 < alignUpConst size kPackedDirectRingPageBytes := by
      have := alignUpConst_ge size kPackedDirectRingPageBytes (by decide)
      omega
    exact Nat.mul_pos hal_pos hcnt

theorem directRingBudgetSlabCapForBytes_bounds (bytes32 bytes16 bytes8 usedBytes budgetBytes : Nat) :
    4 ≤ directRingBudgetSlabCapForBytes bytes32 bytes16 bytes8 usedBytes budgetBytes ∧
    directRingBudgetSlabCapForBytes bytes32 bytes16 bytes8 usedBytes budgetBytes ≤ kDirectRingMaxSlabs := by
  unfold directRingBudgetSlabCapForBytes kDirectRingMaxSlabs
  dsimp only
  generalize (if usedBytes ≤ budgetBytes then budgetBytes - usedBytes else 0) = avail
  split
  · omega
  · split
    · omega
    · split <;> omega

theorem planDirectRingWithBudget_valid (size usedBytes budgetBytes : Nat) :
    let p := planDirectRingWithBudget size usedBytes budgetBytes
    let avail := if usedBytes ≤ budgetBytes then budgetBytes - usedBytes else 0
    p.vaBytes ≤ avail ∧
    (p.slabs = 0 ∨
      (2 ≤ p.slabs ∧
       p.slabs ≤ min (preferredDirectRingSlabs size)
         (directRingBudgetSlabCapForSize size usedBytes budgetBytes))) := by
  unfold planDirectRingWithBudget
  split
  · exact ⟨Nat.zero_le _, Or.inl rfl⟩
  · dsimp only
    exact planDirectRingLoop_valid size (alignUpConst size kPackedDirectRingPageBytes)
      (if usedBytes ≤ budgetBytes then budgetBytes - usedBytes else 0)
      (min (preferredDirectRingSlabs size) (directRingBudgetSlabCapForSize size usedBytes budgetBytes))

theorem planDirectRingWithBudget_preserves_budget (size usedBytes budgetBytes : Nat)
    (hpos : (planDirectRingWithBudget size usedBytes budgetBytes).slabs > 0) :
    usedBytes + (planDirectRingWithBudget size usedBytes budgetBytes).vaBytes ≤ budgetBytes := by
  have hvalid := (planDirectRingWithBudget_valid size usedBytes budgetBytes).1
  by_cases hle : usedBytes ≤ budgetBytes
  · simp only [hle, ↓reduceIte] at hvalid
    omega
  · unfold planDirectRingWithBudget at hpos
    split at hpos
    · change 0 > 0 at hpos; omega
    · rename_i hnz
      have hsz_pos : 0 < size := by
        simp only [Bool.or_eq_true, beq_iff_eq, decide_eq_true_eq, not_or] at hnz
        omega
      have hfail : ∀ c,
          (planDirectRingLoop size (alignUpConst size kPackedDirectRingPageBytes) 0 c).slabs = 0 := by
        intro c
        induction c with
        | zero => unfold planDirectRingLoop; simp
        | succ n ih =>
          unfold planDirectRingLoop
          dsimp only
          split
          · rfl
          · have hbytes_pos := ringPlanBytes_pos size (n + 1) hsz_pos (Nat.succ_pos n)
            unfold directRingPlanBytes at hbytes_pos
            dsimp only at hbytes_pos
            have hnotle : ¬ (ringPlanBytes (computePackedDirectRingLayout size (n + 1))
                (alignUpConst size kPackedDirectRingPageBytes) (n + 1) ≤ 0) := by omega
            simp only [hnotle, ↓reduceIte, Nat.add_sub_cancel]
            exact ih
      dsimp only at hpos
      rw [hfail] at hpos
      omega

private theorem directRingBudgetSlabCapForBytes_cases
    (b32 b16 b8 usedBytes budgetBytes : Nat) :
    let avail := if usedBytes ≤ budgetBytes then budgetBytes - usedBytes else 0
    let cap := directRingBudgetSlabCapForBytes b32 b16 b8 usedBytes budgetBytes
    (cap = kDirectRingMaxSlabs ∧
      b32 ≤ avail ∧
      usedBytes ≤ kDirectRingLowPressureUsedLimitBytes ∧
      b32 ≤ kDirectRingLowPressureUsedLimitBytes - usedBytes ∧
      avail - b32 ≥ kDirectRingModerateAvailFloorBytes) ∨
    (cap = 16 ∧
      b16 ≤ avail ∧
      avail - b16 ≥ kDirectRingModerateAvailFloorBytes) ∨
    (cap = 8 ∧
      b8 ≤ avail ∧
      avail - b8 ≥ kDirectRingHighAvailFloorBytes) ∨
    cap = 4 := by
  unfold directRingBudgetSlabCapForBytes
  dsimp only
  generalize (if usedBytes ≤ budgetBytes then budgetBytes - usedBytes else 0) = avail
  split
  · rename_i hc1
    simp only [Bool.and_eq_true, decide_eq_true_eq] at hc1
    exact Or.inl ⟨rfl, hc1.1.1.1, hc1.1.1.2, hc1.1.2, hc1.2⟩
  · split
    · rename_i _ hc2
      simp only [Bool.and_eq_true, decide_eq_true_eq] at hc2
      exact Or.inr (Or.inl ⟨rfl, hc2.1, hc2.2⟩)
    · split
      · rename_i _ _ hc3
        simp only [Bool.and_eq_true, decide_eq_true_eq] at hc3
        exact Or.inr (Or.inr (Or.inl ⟨rfl, hc3.1, hc3.2⟩))
      · exact Or.inr (Or.inr (Or.inr rfl))

private theorem avail_sub_ge_implies_budget (usedBytes budgetBytes b floor : Nat)
    (hpos : 0 < floor)
    (_hleA : b ≤ (if usedBytes ≤ budgetBytes then budgetBytes - usedBytes else 0))
    (hrem : (if usedBytes ≤ budgetBytes then budgetBytes - usedBytes else 0) - b ≥ floor) :
    usedBytes + b + floor ≤ budgetBytes := by
  by_cases hle : usedBytes ≤ budgetBytes
  · simp only [hle, ↓reduceIte] at _hleA hrem; omega
  · simp only [hle, ↓reduceIte] at hrem; omega

theorem planDirectRingWithBudget_low_pressure_no_overshoot (size usedBytes budgetBytes : Nat)
    (h32 : (planDirectRingWithBudget size usedBytes budgetBytes).slabs > 16) :
    usedBytes + (planDirectRingWithBudget size usedBytes budgetBytes).vaBytes ≤
      kDirectRingLowPressureUsedLimitBytes := by
  have hvalid := (planDirectRingWithBudget_valid size usedBytes budgetBytes).2
  have hcapGt : 16 < directRingBudgetSlabCapForSize size usedBytes budgetBytes := by
    rcases hvalid with h0 | ⟨_, hle⟩ <;> omega
  have hcases := directRingBudgetSlabCapForBytes_cases
    (directRingPlanBytes size (min (preferredDirectRingSlabs size) kDirectRingMaxSlabs))
    (directRingPlanBytes size (min (preferredDirectRingSlabs size) 16))
    (directRingPlanBytes size (min (preferredDirectRingSlabs size) 8))
    usedBytes budgetBytes
  dsimp only at hcases
  rcases hcases with ⟨hcap, hleA, huLe, hbLe, _⟩ | ⟨hcap, _, _⟩ | ⟨hcap, _, _⟩ | hcap
  · unfold planDirectRingWithBudget at h32 ⊢
    split at h32
    · change 0 > 16 at h32; omega
    · rename_i hnz
      have hfalse : (size == 0 || decide (size > kDirectRingMaxSize)) = false := by
        cases hv : (size == 0 || decide (size > kDirectRingMaxSize))
        · rfl
        · exact absurd hv hnz
      simp only [hfalse, Bool.false_eq_true, ↓reduceIte]
      have hcapEq : directRingBudgetSlabCapForSize size usedBytes budgetBytes = kDirectRingMaxSlabs := hcap
      rw [hcapEq]
      have hge2 : 2 ≤ min (preferredDirectRingSlabs size) kDirectRingMaxSlabs := by
        have := (preferredDirectRingSlabs_bounds size).1; unfold kDirectRingMaxSlabs; omega
      rw [planDirectRingLoop_exact size (alignUpConst size kPackedDirectRingPageBytes) _ _ hge2 hleA]
      dsimp only
      unfold directRingPlanBytes at hbLe
      dsimp only at hbLe
      omega
  · rw [show directRingBudgetSlabCapForSize size usedBytes budgetBytes = 16 from hcap] at hcapGt; omega
  · rw [show directRingBudgetSlabCapForSize size usedBytes budgetBytes = 8 from hcap] at hcapGt; omega
  · rw [show directRingBudgetSlabCapForSize size usedBytes budgetBytes = 4 from hcap] at hcapGt; omega

theorem planDirectRingWithBudget_moderate_no_overshoot (size usedBytes budgetBytes : Nat)
    (h16 : (planDirectRingWithBudget size usedBytes budgetBytes).slabs > 8) :
    usedBytes + (planDirectRingWithBudget size usedBytes budgetBytes).vaBytes +
      kDirectRingModerateAvailFloorBytes ≤ budgetBytes := by
  have hvalid := (planDirectRingWithBudget_valid size usedBytes budgetBytes).2
  have hcapGt : 8 < directRingBudgetSlabCapForSize size usedBytes budgetBytes := by
    rcases hvalid with h0 | ⟨_, hle⟩ <;> omega
  have hcases := directRingBudgetSlabCapForBytes_cases
    (directRingPlanBytes size (min (preferredDirectRingSlabs size) kDirectRingMaxSlabs))
    (directRingPlanBytes size (min (preferredDirectRingSlabs size) 16))
    (directRingPlanBytes size (min (preferredDirectRingSlabs size) 8))
    usedBytes budgetBytes
  dsimp only at hcases
  rcases hcases with ⟨hcap, hleA, _, _, hrem⟩ | ⟨hcap, hleA, hrem⟩ | ⟨hcap, _, _⟩ | hcap
  · unfold planDirectRingWithBudget at h16 ⊢
    split at h16
    · change 0 > 8 at h16; omega
    · rename_i hnz
      have hfalse : (size == 0 || decide (size > kDirectRingMaxSize)) = false := by
        cases hv : (size == 0 || decide (size > kDirectRingMaxSize))
        · rfl
        · exact absurd hv hnz
      simp only [hfalse, Bool.false_eq_true, ↓reduceIte]
      rw [show directRingBudgetSlabCapForSize size usedBytes budgetBytes = kDirectRingMaxSlabs from hcap]
      have hge2 : 2 ≤ min (preferredDirectRingSlabs size) kDirectRingMaxSlabs := by
        have := (preferredDirectRingSlabs_bounds size).1; unfold kDirectRingMaxSlabs; omega
      rw [planDirectRingLoop_exact size (alignUpConst size kPackedDirectRingPageBytes) _ _ hge2 hleA]
      dsimp only
      exact avail_sub_ge_implies_budget usedBytes budgetBytes _ _ (by decide) hleA hrem
  · unfold planDirectRingWithBudget at h16 ⊢
    split at h16
    · change 0 > 8 at h16; omega
    · rename_i hnz
      have hfalse : (size == 0 || decide (size > kDirectRingMaxSize)) = false := by
        cases hv : (size == 0 || decide (size > kDirectRingMaxSize))
        · rfl
        · exact absurd hv hnz
      simp only [hfalse, Bool.false_eq_true, ↓reduceIte]
      rw [show directRingBudgetSlabCapForSize size usedBytes budgetBytes = 16 from hcap]
      have hge2 : 2 ≤ min (preferredDirectRingSlabs size) 16 := by
        have := (preferredDirectRingSlabs_bounds size).1; omega
      rw [planDirectRingLoop_exact size (alignUpConst size kPackedDirectRingPageBytes) _ _ hge2 hleA]
      dsimp only
      exact avail_sub_ge_implies_budget usedBytes budgetBytes _ _ (by decide) hleA hrem
  · rw [show directRingBudgetSlabCapForSize size usedBytes budgetBytes = 8 from hcap] at hcapGt; omega
  · rw [show directRingBudgetSlabCapForSize size usedBytes budgetBytes = 4 from hcap] at hcapGt; omega

theorem planDirectRingWithBudget_high_no_overshoot (size usedBytes budgetBytes : Nat)
    (h8 : (planDirectRingWithBudget size usedBytes budgetBytes).slabs > 4) :
    usedBytes + (planDirectRingWithBudget size usedBytes budgetBytes).vaBytes +
      kDirectRingHighAvailFloorBytes ≤ budgetBytes := by
  have hvalid := (planDirectRingWithBudget_valid size usedBytes budgetBytes).2
  have hcapGt : 4 < directRingBudgetSlabCapForSize size usedBytes budgetBytes := by
    rcases hvalid with h0 | ⟨_, hle⟩ <;> omega
  have hFloor : kDirectRingHighAvailFloorBytes ≤ kDirectRingModerateAvailFloorBytes := by decide
  have hcases := directRingBudgetSlabCapForBytes_cases
    (directRingPlanBytes size (min (preferredDirectRingSlabs size) kDirectRingMaxSlabs))
    (directRingPlanBytes size (min (preferredDirectRingSlabs size) 16))
    (directRingPlanBytes size (min (preferredDirectRingSlabs size) 8))
    usedBytes budgetBytes
  dsimp only at hcases
  rcases hcases with ⟨hcap, hleA, _, _, hrem⟩ | ⟨hcap, hleA, hrem⟩ | ⟨hcap, hleA, hrem⟩ | hcap
  · unfold planDirectRingWithBudget at h8 ⊢
    split at h8
    · change 0 > 4 at h8; omega
    · rename_i hnz
      have hfalse : (size == 0 || decide (size > kDirectRingMaxSize)) = false := by
        cases hv : (size == 0 || decide (size > kDirectRingMaxSize))
        · rfl
        · exact absurd hv hnz
      simp only [hfalse, Bool.false_eq_true, ↓reduceIte]
      rw [show directRingBudgetSlabCapForSize size usedBytes budgetBytes = kDirectRingMaxSlabs from hcap]
      have hge2 : 2 ≤ min (preferredDirectRingSlabs size) kDirectRingMaxSlabs := by
        have := (preferredDirectRingSlabs_bounds size).1; unfold kDirectRingMaxSlabs; omega
      rw [planDirectRingLoop_exact size (alignUpConst size kPackedDirectRingPageBytes) _ _ hge2 hleA]
      dsimp only
      exact avail_sub_ge_implies_budget usedBytes budgetBytes _ _ (by decide) hleA
        (Nat.le_trans hFloor hrem)
  · unfold planDirectRingWithBudget at h8 ⊢
    split at h8
    · change 0 > 4 at h8; omega
    · rename_i hnz
      have hfalse : (size == 0 || decide (size > kDirectRingMaxSize)) = false := by
        cases hv : (size == 0 || decide (size > kDirectRingMaxSize))
        · rfl
        · exact absurd hv hnz
      simp only [hfalse, Bool.false_eq_true, ↓reduceIte]
      rw [show directRingBudgetSlabCapForSize size usedBytes budgetBytes = 16 from hcap]
      have hge2 : 2 ≤ min (preferredDirectRingSlabs size) 16 := by
        have := (preferredDirectRingSlabs_bounds size).1; omega
      rw [planDirectRingLoop_exact size (alignUpConst size kPackedDirectRingPageBytes) _ _ hge2 hleA]
      dsimp only
      exact avail_sub_ge_implies_budget usedBytes budgetBytes _ _ (by decide) hleA
        (Nat.le_trans hFloor hrem)
  · unfold planDirectRingWithBudget at h8 ⊢
    split at h8
    · change 0 > 4 at h8; omega
    · rename_i hnz
      have hfalse : (size == 0 || decide (size > kDirectRingMaxSize)) = false := by
        cases hv : (size == 0 || decide (size > kDirectRingMaxSize))
        · rfl
        · exact absurd hv hnz
      simp only [hfalse, Bool.false_eq_true, ↓reduceIte]
      rw [show directRingBudgetSlabCapForSize size usedBytes budgetBytes = 8 from hcap]
      have hge2 : 2 ≤ min (preferredDirectRingSlabs size) 8 := by
        have := (preferredDirectRingSlabs_bounds size).1; omega
      rw [planDirectRingLoop_exact size (alignUpConst size kPackedDirectRingPageBytes) _ _ hge2 hleA]
      dsimp only
      exact avail_sub_ge_implies_budget usedBytes budgetBytes _ _ (by decide) hleA hrem
  · rw [show directRingBudgetSlabCapForSize size usedBytes budgetBytes = 4 from hcap] at hcapGt; omega

theorem planDirectRingWithBudget_moderate_pressure_caps_16 (size usedBytes budgetBytes : Nat)
    (hmod : kDirectRingLowPressureUsedLimitBytes ≤ usedBytes) :
    (planDirectRingWithBudget size usedBytes budgetBytes).slabs ≤ 16 := by
  by_cases hgt : (planDirectRingWithBudget size usedBytes budgetBytes).slabs > 16
  · have hno := planDirectRingWithBudget_low_pressure_no_overshoot size usedBytes budgetBytes hgt
    have hbad_false : ¬ ((size == 0 || decide (size > kDirectRingMaxSize)) = true) := by
      intro hbad
      unfold planDirectRingWithBudget at hgt
      simp only [hbad, ↓reduceIte] at hgt
      change 0 > 16 at hgt; omega
    have hsz : 0 < size := by
      simp only [Bool.or_eq_true, beq_iff_eq, decide_eq_true_eq, not_or] at hbad_false
      omega
    have hva_pos : 0 < (planDirectRingWithBudget size usedBytes budgetBytes).vaBytes := by
      have hloop : ∀ av c,
          0 < (planDirectRingLoop size (alignUpConst size kPackedDirectRingPageBytes) av c).slabs →
          0 < (planDirectRingLoop size (alignUpConst size kPackedDirectRingPageBytes) av c).vaBytes := by
        intro av c
        induction c with
        | zero => unfold planDirectRingLoop; simp
        | succ n ih =>
          unfold planDirectRingLoop
          dsimp only
          split
          · intro h; change 0 > 0 at h; omega
          · split
            · intro _
              have hp := ringPlanBytes_pos size (n + 1) hsz (Nat.succ_pos n)
              unfold directRingPlanBytes at hp
              dsimp only at hp
              exact hp
            · simp only [Nat.add_sub_cancel]; exact ih
      have hfalse : (size == 0 || decide (size > kDirectRingMaxSize)) = false := by
        cases hv : (size == 0 || decide (size > kDirectRingMaxSize))
        · rfl
        · exact absurd hv hbad_false
      unfold planDirectRingWithBudget at hgt ⊢
      simp only [hfalse, Bool.false_eq_true, ↓reduceIte] at hgt ⊢
      exact hloop _ _ (by omega)
    omega
  · omega

/-! ### Rename Ring TTL Trim & Managed Partial GPU Patch -/

def trimLoop (slots : Array RenameSlotMeta) (activeIndex completedSeqId minKeep ttlSeqs : Nat) :
    Nat → Nat → Nat
  | idx, acc =>
    if _hgt : idx > minKeep then
      let i := idx - 1
      if _hlt : i < slots.size then
        if i == activeIndex then
          acc
        else
          let slotMeta := slots[i]
          if slotMeta.replayResident || slotMeta.lastUsedSeqId > completedSeqId then
            acc
          else if completedSeqId - slotMeta.lastUsedSeqId < ttlSeqs then
            acc
          else
            trimLoop slots activeIndex completedSeqId minKeep ttlSeqs i (acc + 1)
      else
        acc
    else
      acc

def computeRenameRingTrimCount
    (slots : Array RenameSlotMeta) (activeIndex directRingSlabCount completedSeqId : Nat)
    (minKeep : Nat := kRenameRingKeepMinSlots)
    (ttlSeqs : Nat := kRenameRingTrimTtlSeqs) : Nat :=
  if directRingSlabCount != 0 || slots.size ≤ minKeep then
    0
  else
    trimLoop slots activeIndex completedSeqId minKeep ttlSeqs slots.size 0

theorem trimLoop_sound (slots : Array RenameSlotMeta) (activeIndex completedSeqId minKeep ttlSeqs : Nat)
    (idx acc : Nat) (hmin : minKeep ≤ idx) (hidx : idx ≤ slots.size) (hinv : idx + acc = slots.size)
    (hprev : ∀ j (hj : j < slots.size), idx ≤ j →
      j ≠ activeIndex ∧ slots[j].replayResident = false ∧
      slots[j].lastUsedSeqId ≤ completedSeqId ∧
      completedSeqId - slots[j].lastUsedSeqId ≥ ttlSeqs) :
    let k := trimLoop slots activeIndex completedSeqId minKeep ttlSeqs idx acc
    minKeep + k ≤ slots.size ∧
    ∀ j (hj : j < slots.size), slots.size - k ≤ j →
      j ≠ activeIndex ∧ slots[j].replayResident = false ∧
      slots[j].lastUsedSeqId ≤ completedSeqId ∧
      completedSeqId - slots[j].lastUsedSeqId ≥ ttlSeqs := by
  induction idx generalizing acc with
  | zero =>
    unfold trimLoop
    simp only [Nat.not_lt_zero, ↓reduceDIte]
    refine ⟨by omega, fun j hj hge => hprev j hj (by omega)⟩
  | succ idx ih =>
    unfold trimLoop
    by_cases hgt : idx + 1 > minKeep
    · simp only [hgt, ↓reduceDIte, Nat.add_sub_cancel]
      have hlt : idx < slots.size := by omega
      simp only [hlt, ↓reduceDIte]
      by_cases hact : (idx == activeIndex) = true
      · simp only [hact, ↓reduceIte]
        exact ⟨by omega, fun j hj hge => hprev j hj (by omega)⟩
      · have hactF : (idx == activeIndex) = false := by
          cases hv : (idx == activeIndex) <;> simp_all
        simp only [hactF, Bool.false_eq_true, ↓reduceIte]
        by_cases hbusy : (slots[idx].replayResident || slots[idx].lastUsedSeqId > completedSeqId) = true
        · simp only [hbusy, ↓reduceIte]
          exact ⟨by omega, fun j hj hge => hprev j hj (by omega)⟩
        · have hbusyF : (slots[idx].replayResident || slots[idx].lastUsedSeqId > completedSeqId) = false := by
            cases hv : (slots[idx].replayResident || slots[idx].lastUsedSeqId > completedSeqId) <;> simp_all
          simp only [hbusyF, Bool.false_eq_true, ↓reduceIte]
          by_cases httl : completedSeqId - slots[idx].lastUsedSeqId < ttlSeqs
          · simp only [httl, ↓reduceIte]
            exact ⟨by omega, fun j hj hge => hprev j hj (by omega)⟩
          · simp only [httl, ↓reduceIte]
            have hactNe : idx ≠ activeIndex := by
              simp only [beq_iff_eq] at hact; exact hact
            simp only [Bool.or_eq_true, decide_eq_true_eq, not_or] at hbusy
            have hresFalse : slots[idx].replayResident = false := by
              cases hv : slots[idx].replayResident <;> simp_all
            apply ih (acc + 1) (by omega) (by omega) (by omega)
            intro j hj hge
            by_cases hjeq : j = idx
            · subst hjeq
              exact ⟨hactNe, hresFalse, by omega, by omega⟩
            · exact hprev j hj (by omega)
    · simp only [hgt, ↓reduceDIte]
      exact ⟨by omega, fun j hj hge => hprev j hj (by omega)⟩

/-- `computeRenameRingTrimCount` never trims `activeIndex`, any replay-resident or in-flight slot,
or any slot within `minKeep` or younger than `ttlSeqs`. -/
theorem computeRenameRingTrimCount_safe
    (slots : Array RenameSlotMeta) (activeIndex directRingSlabCount completedSeqId minKeep ttlSeqs : Nat) :
    let k := computeRenameRingTrimCount slots activeIndex directRingSlabCount completedSeqId minKeep ttlSeqs
    (k = 0 ∨ (directRingSlabCount = 0 ∧ minKeep + k ≤ slots.size)) ∧
    ∀ j (hj : j < slots.size), slots.size - k ≤ j →
      j ≠ activeIndex ∧ slots[j].replayResident = false ∧
      slots[j].lastUsedSeqId ≤ completedSeqId ∧
      completedSeqId - slots[j].lastUsedSeqId ≥ ttlSeqs := by
  unfold computeRenameRingTrimCount
  split
  · refine ⟨Or.inl rfl, fun j hj hge => by omega⟩
  · rename_i hcond
    simp only [Bool.or_eq_true, bne_iff_ne, decide_eq_true_eq, not_or] at hcond
    have hdirZero : directRingSlabCount = 0 := Classical.byContradiction hcond.1
    have hres := trimLoop_sound slots activeIndex completedSeqId minKeep ttlSeqs slots.size 0
      (by omega) (Nat.le_refl _) (by omega) (fun j hj hge => by omega)
    exact ⟨Or.inr ⟨hdirZero, hres.1⟩, hres.2⟩

def shouldUseManagedPartialGpuPatch (bufferSize lockSize : Nat) (activeBusy : Bool) : Bool :=
  activeBusy &&
  bufferSize ≥ kManagedPartialPatchMinBufferBytes &&
  lockSize > 0 &&
  lockSize ≤ bufferSize / kManagedPartialPatchMaxFractionDenom

/-- Pure scalar direct-ring slot retirement predicate for PE `chooseRetiredSlab`. -/
def isDirectRingRetiredSlab (activeIdx slotIdx : Nat) (direct : Bool)
    (lastUse completed : Nat) : Bool :=
  (!direct || slotIdx != activeIdx) && lastUse <= completed

theorem isDirectRingRetiredSlab_safe (activeIdx slotIdx : Nat) (direct : Bool)
    (lastUse completed : Nat)
    (h : isDirectRingRetiredSlab activeIdx slotIdx direct lastUse completed = true) :
    lastUse ≤ completed ∧ (direct = true → slotIdx ≠ activeIdx) := by
  unfold isDirectRingRetiredSlab at h
  simp only [Bool.and_eq_true, Bool.or_eq_true, Bool.not_eq_true', bne_iff_ne,
    decide_eq_true_eq] at h
  refine ⟨h.2, fun hd => ?_⟩
  rcases h.1 with hf | hne
  · rw [hd] at hf; cases hf
  · exact hne

inductive ManagedUmaLockAction where
  | directMap
  | partialPatch
  | drainAndRetry
  deriving Repr, DecidableEq, BEq

def ManagedUmaLockAction.toNat : ManagedUmaLockAction → Nat
  | .directMap => 0
  | .partialPatch => 1
  | .drainAndRetry => 2

def planManagedUmaLockAction (bufferSize lockSize : Nat) (readOnly activeBusy : Bool)
    (pendingPatchCount pendingPatchBytes : Nat) (lockOverlapsPending : Bool) :
    ManagedUmaLockAction :=
  if readOnly then
    if pendingPatchCount == 0 || !lockOverlapsPending then .directMap else .drainAndRetry
  else
    let effectiveBusy := activeBusy || decide (pendingPatchCount > 0)
    if shouldUseManagedPartialGpuPatch bufferSize lockSize effectiveBusy &&
        decide (pendingPatchCount < kManagedPartialPatchOverlayMaxEntries) &&
        decide (lockSize ≤ kManagedPartialPatchOverlayMaxBytes) &&
        decide (pendingPatchBytes ≤ kManagedPartialPatchOverlayMaxBytes - lockSize) then
      .partialPatch
    else if pendingPatchCount > 0 then
      .drainAndRetry
    else
      .directMap

def planManagedUmaLockActionCode (bufferSize lockSize : Nat) (readOnly activeBusy : Bool)
    (pendingPatchCount pendingPatchBytes : Nat) (lockOverlapsPending : Bool) : Nat :=
  if readOnly then
    if pendingPatchCount == 0 || !lockOverlapsPending then 0 else 2
  else if shouldUseManagedPartialGpuPatch bufferSize lockSize
        (activeBusy || decide (pendingPatchCount > 0)) &&
      decide (pendingPatchCount < kManagedPartialPatchOverlayMaxEntries) &&
      decide (lockSize ≤ kManagedPartialPatchOverlayMaxBytes) &&
      decide (pendingPatchBytes ≤ kManagedPartialPatchOverlayMaxBytes - lockSize) then
    1
  else if pendingPatchCount > 0 then
    2
  else
    0

theorem planManagedUmaLockActionCode_eq (bufferSize lockSize : Nat) (readOnly activeBusy : Bool)
    (pendingPatchCount pendingPatchBytes : Nat) (lockOverlapsPending : Bool) :
    planManagedUmaLockActionCode bufferSize lockSize readOnly activeBusy
      pendingPatchCount pendingPatchBytes lockOverlapsPending =
    (planManagedUmaLockAction bufferSize lockSize readOnly activeBusy
      pendingPatchCount pendingPatchBytes lockOverlapsPending).toNat := by
  unfold planManagedUmaLockActionCode planManagedUmaLockAction
  cases readOnly <;> simp only [Bool.false_eq_true, ↓reduceIte]
  · split <;> try rfl
    split <;> rfl
  · split <;> rfl

theorem planManagedUmaLockAction_writable_directMap_requires_no_pending
    (bufferSize lockSize : Nat) (activeBusy : Bool)
    (pendingPatchCount pendingPatchBytes : Nat) (lockOverlapsPending : Bool)
    (h : planManagedUmaLockAction bufferSize lockSize false activeBusy
      pendingPatchCount pendingPatchBytes lockOverlapsPending = .directMap) :
    pendingPatchCount = 0 := by
  unfold planManagedUmaLockAction at h
  simp only [Bool.false_eq_true, ↓reduceIte] at h
  split at h
  · cases h
  · split at h
    · cases h
    · omega

theorem planManagedUmaLockAction_readonly_directMap_safe
    (bufferSize lockSize : Nat) (activeBusy : Bool)
    (pendingPatchCount pendingPatchBytes : Nat) (lockOverlapsPending : Bool)
    (h : planManagedUmaLockAction bufferSize lockSize true activeBusy
      pendingPatchCount pendingPatchBytes lockOverlapsPending = .directMap) :
    pendingPatchCount = 0 ∨ lockOverlapsPending = false := by
  unfold planManagedUmaLockAction at h
  simp only [↓reduceIte] at h
  split at h
  · rename_i hc
    simp only [Bool.or_eq_true, beq_iff_eq, Bool.not_eq_true'] at hc
    exact hc
  · cases h

theorem planManagedUmaLockAction_partialPatch_bounds
    (bufferSize lockSize : Nat) (readOnly activeBusy : Bool)
    (pendingPatchCount pendingPatchBytes : Nat) (lockOverlapsPending : Bool)
    (h : planManagedUmaLockAction bufferSize lockSize readOnly activeBusy
      pendingPatchCount pendingPatchBytes lockOverlapsPending = .partialPatch) :
    readOnly = false ∧
    shouldUseManagedPartialGpuPatch bufferSize lockSize
      (activeBusy || decide (pendingPatchCount > 0)) = true ∧
    pendingPatchCount < kManagedPartialPatchOverlayMaxEntries ∧
    lockSize ≤ kManagedPartialPatchOverlayMaxBytes ∧
    pendingPatchBytes + lockSize ≤ kManagedPartialPatchOverlayMaxBytes := by
  unfold planManagedUmaLockAction at h
  cases readOnly
  · simp only [Bool.false_eq_true, ↓reduceIte] at h
    split at h
    · rename_i hc
      simp only [Bool.and_eq_true, decide_eq_true_eq] at hc
      exact ⟨rfl, hc.1.1.1, hc.1.1.2, hc.1.2, by omega⟩
    · split at h <;> cases h
  · simp only [↓reduceIte] at h
    split at h <;> cases h

theorem planManagedUmaLockAction_chained_no_drain
    (bufferSize lockSize : Nat) (activeBusy : Bool)
    (pendingPatchCount pendingPatchBytes : Nat) (lockOverlapsPending : Bool)
    (hPos : pendingPatchCount > 0)
    (hPatch : shouldUseManagedPartialGpuPatch bufferSize lockSize true = true)
    (hCnt : pendingPatchCount < kManagedPartialPatchOverlayMaxEntries)
    (hLock : lockSize ≤ kManagedPartialPatchOverlayMaxBytes)
    (hBytes : pendingPatchBytes ≤ kManagedPartialPatchOverlayMaxBytes - lockSize) :
    planManagedUmaLockAction bufferSize lockSize false activeBusy
      pendingPatchCount pendingPatchBytes lockOverlapsPending = .partialPatch := by
  unfold planManagedUmaLockAction
  simp only [Bool.false_eq_true, ↓reduceIte, decide_eq_true hPos, Bool.or_true,
    hPatch, hCnt, decide_true, hLock, hBytes, Bool.and_self]

def canDeferManagedLockRingIngest
    (allowDirectMapping isManaged notShared noCpuStorage isReadOnly notDrawTimeUpload : Bool)
    (bufferSize lockSize : Nat) : Bool :=
  allowDirectMapping && isManaged && notShared && noCpuStorage && !isReadOnly &&
  notDrawTimeUpload && shouldUseManagedPartialGpuPatch bufferSize lockSize true

def shouldFlushOrderedManagedPatchBeforeSlot
    (patchAfterProducerSeq nextSlotSeq : Nat) : Bool :=
  patchAfterProducerSeq < nextSlotSeq

theorem canDeferManagedLockRingIngest_never_readonly_or_empty
    (allowDirectMapping isManaged notShared noCpuStorage isReadOnly notDrawTimeUpload : Bool)
    (bufferSize lockSize : Nat)
    (h : isReadOnly = true ∨ notDrawTimeUpload = false ∨ lockSize = 0) :
    canDeferManagedLockRingIngest allowDirectMapping isManaged notShared noCpuStorage
      isReadOnly notDrawTimeUpload bufferSize lockSize = false := by
  rcases h with hro | hdtu | hempty
  · subst hro
    simp [canDeferManagedLockRingIngest]
  · subst hdtu
    simp [canDeferManagedLockRingIngest]
  · subst hempty
    simp [canDeferManagedLockRingIngest, shouldUseManagedPartialGpuPatch]

theorem canDeferManagedLockRingIngest_selects_partialPatch_when_unIngested
    (allowDirectMapping isManaged notShared noCpuStorage isReadOnly notDrawTimeUpload activeBusy
      ringUnIngested overlaps : Bool)
    (bufferSize lockSize pendingPatchCount pendingPatchBytes : Nat)
    (hDefer : canDeferManagedLockRingIngest allowDirectMapping isManaged notShared noCpuStorage
      isReadOnly notDrawTimeUpload bufferSize lockSize = true)
    (hUnIngested : ringUnIngested = true)
    (hCnt : pendingPatchCount < kManagedPartialPatchOverlayMaxEntries)
    (hLock : lockSize ≤ kManagedPartialPatchOverlayMaxBytes)
    (hBytes : pendingPatchBytes ≤ kManagedPartialPatchOverlayMaxBytes - lockSize) :
    planManagedUmaLockAction bufferSize lockSize isReadOnly (activeBusy || ringUnIngested)
      pendingPatchCount pendingPatchBytes overlaps = .partialPatch := by
  unfold canDeferManagedLockRingIngest at hDefer
  simp only [Bool.and_eq_true, Bool.not_eq_true'] at hDefer
  rcases hDefer with ⟨⟨⟨⟨⟨⟨_, _⟩, _⟩, _⟩, hro⟩, _⟩, hPatch⟩
  subst hro
  subst hUnIngested
  unfold planManagedUmaLockAction
  simp only [Bool.false_eq_true, ↓reduceIte, Bool.or_true, Bool.true_or,
    hPatch, hCnt, decide_true, hLock, hBytes, Bool.and_self]

theorem shouldFlushOrderedManagedPatchBeforeSlot_strict_order
    (patchAfterProducerSeq nextSlotSeq : Nat) :
    shouldFlushOrderedManagedPatchBeforeSlot patchAfterProducerSeq nextSlotSeq = true ↔
    patchAfterProducerSeq < nextSlotSeq := by
  unfold shouldFlushOrderedManagedPatchBeforeSlot
  exact decide_eq_true_iff

/-! ### Bounded `Fin.foldl` Extracted Variants (`R-VERIF-22.6`) -/

def selectDiscardRenameSlotBounded (slots : Array RenameSlotMeta)
    (activeIndex completedSeqId : Nat) : RenameSlotChoice :=
  let activeOk :=
    if h : activeIndex < slots.size then
      isSlotReusable slots[activeIndex] completedSeqId
    else
      false
  if activeOk then
    { selection := .activeIdle, slotIndex := activeIndex }
  else
    Fin.foldl slots.size (fun acc idx =>
      let i := idx.val
      if acc.selection != .fresh then
        acc
      else if i != activeIndex && isSlotReusable slots[i] completedSeqId then
        { selection := .reusedIdle, slotIndex := i }
      else
        acc)
      { selection := .fresh, slotIndex := slots.size }

private def findReusedFoldStep (slots : Array RenameSlotMeta) (activeIndex completedSeqId : Nat)
    (acc : RenameSlotChoice) (pos : Nat) : RenameSlotChoice :=
  if h : pos < slots.size then
    if acc.selection != .fresh then
      acc
    else if pos != activeIndex && isSlotReusable slots[pos] completedSeqId then
      { selection := .reusedIdle, slotIndex := pos }
    else
      acc
  else
    acc

private theorem selection_bne_fresh_true {s : BufferBackingSelection} (h : s ≠ .fresh) :
    (s != .fresh) = true := by
  cases s with
  | activeIdle => rfl
  | reusedIdle => rfl
  | fresh => exact absurd rfl h

private theorem fin_foldl_findReused_keep (slots : Array RenameSlotMeta)
    (activeIndex completedSeqId : Nat) :
    ∀ (m start : Nat) (acc : RenameSlotChoice), acc.selection ≠ .fresh →
      Fin.foldl m (fun a i => findReusedFoldStep slots activeIndex completedSeqId a (start + i.val)) acc = acc := by
  intro m
  induction m with
  | zero =>
    intro start acc _
    exact Fin.foldl_zero _ _
  | succ m ih =>
    intro start acc hne
    rw [Fin.foldl_succ]
    simp only [Fin.val_zero, Nat.add_zero]
    have hstep : findReusedFoldStep slots activeIndex completedSeqId acc start = acc := by
      unfold findReusedFoldStep
      split
      · simp [selection_bne_fresh_true hne]
      · rfl
    rw [hstep]
    have hfn : (fun a (i : Fin m) =>
        findReusedFoldStep slots activeIndex completedSeqId a (start + i.succ.val)) =
      (fun a (i : Fin m) =>
        findReusedFoldStep slots activeIndex completedSeqId a ((start + 1) + i.val)) := by
      funext a i
      have : start + i.succ.val = (start + 1) + i.val := by simp [Fin.val_succ]; omega
      rw [this]
    rw [hfn]
    exact ih (start + 1) acc hne

private theorem fin_foldl_findReused_eq_aux (slots : Array RenameSlotMeta)
    (activeIndex completedSeqId : Nat) :
    ∀ (rem : Nat) (_hrem : rem ≤ slots.size),
      Fin.foldl rem (fun a i =>
        findReusedFoldStep slots activeIndex completedSeqId a (slots.size - rem + i.val))
        { selection := .fresh, slotIndex := slots.size } =
      match findReusedIdleAux slots activeIndex completedSeqId rem with
      | some idx => { selection := .reusedIdle, slotIndex := idx }
      | none => { selection := .fresh, slotIndex := slots.size } := by
  intro rem
  induction rem with
  | zero =>
    intro _
    rw [Fin.foldl_zero]
    rfl
  | succ r ih =>
    intro hrem
    rw [Fin.foldl_succ]
    simp only [Fin.val_zero, Nat.add_zero]
    have hi : slots.size - (r + 1) < slots.size := by omega
    unfold findReusedIdleAux
    simp only [hi, ↓reduceDIte]
    have hstep : findReusedFoldStep slots activeIndex completedSeqId
        { selection := .fresh, slotIndex := slots.size } (slots.size - (r + 1)) =
      if (slots.size - (r + 1) != activeIndex &&
          isSlotReusable slots[slots.size - (r + 1)] completedSeqId) = true then
        { selection := .reusedIdle, slotIndex := slots.size - (r + 1) }
      else
        { selection := .fresh, slotIndex := slots.size } := by
      unfold findReusedFoldStep
      simp only [hi, ↓reduceDIte]
      have hff : (BufferBackingSelection.fresh != BufferBackingSelection.fresh) = false := rfl
      simp [hff]
    rw [hstep]
    split
    · rename_i hhit
      have hfn : (fun a (i : Fin r) =>
          findReusedFoldStep slots activeIndex completedSeqId a (slots.size - (r + 1) + i.succ.val)) =
        (fun a (i : Fin r) =>
          findReusedFoldStep slots activeIndex completedSeqId a ((slots.size - (r + 1) + 1) + i.val)) := by
        funext a i
        have : slots.size - (r + 1) + i.succ.val = (slots.size - (r + 1) + 1) + i.val := by
          simp [Fin.val_succ]; omega
        rw [this]
      rw [hfn]
      exact fin_foldl_findReused_keep slots activeIndex completedSeqId r
        (slots.size - (r + 1) + 1)
        { selection := .reusedIdle, slotIndex := slots.size - (r + 1) }
        (fun h => by cases h)
    · rename_i hmiss
      have hfn : (fun a (i : Fin r) =>
          findReusedFoldStep slots activeIndex completedSeqId a (slots.size - (r + 1) + i.succ.val)) =
        (fun a (i : Fin r) =>
          findReusedFoldStep slots activeIndex completedSeqId a (slots.size - r + i.val)) := by
        funext a i
        have : slots.size - (r + 1) + i.succ.val = slots.size - r + i.val := by
          simp [Fin.val_succ]; omega
        rw [this]
      rw [hfn]
      exact ih (by omega)

theorem selectDiscardRenameSlotBounded_eq (slots : Array RenameSlotMeta)
    (activeIndex completedSeqId : Nat) :
    selectDiscardRenameSlotBounded slots activeIndex completedSeqId =
    selectDiscardRenameSlot slots activeIndex completedSeqId := by
  unfold selectDiscardRenameSlotBounded selectDiscardRenameSlot
  by_cases hact : activeIndex < slots.size
  · simp only [hact, ↓reduceDIte]
    by_cases hre : isSlotReusable slots[activeIndex] completedSeqId = true
    · simp [hre]
    · simp only [hre, Bool.false_eq_true, ↓reduceIte]
      have hfold := fin_foldl_findReused_eq_aux slots activeIndex completedSeqId
        slots.size (Nat.le_refl _)
      rw [← hfold]
      have hfn : (fun (acc : RenameSlotChoice) (idx : Fin slots.size) =>
          if acc.selection != .fresh then acc
          else if idx.val != activeIndex && isSlotReusable slots[idx.val] completedSeqId then
            { selection := .reusedIdle, slotIndex := idx.val }
          else acc) =
        (fun a (i : Fin slots.size) =>
          findReusedFoldStep slots activeIndex completedSeqId a (slots.size - slots.size + i.val)) := by
        funext a i
        simp only [Nat.sub_self, Nat.zero_add, findReusedFoldStep, i.isLt, ↓reduceDIte]
      rw [hfn]
  · simp only [hact, ↓reduceDIte, Bool.false_eq_true, ↓reduceIte]
    have hfold := fin_foldl_findReused_eq_aux slots activeIndex completedSeqId
      slots.size (Nat.le_refl _)
    rw [← hfold]
    have hfn : (fun (acc : RenameSlotChoice) (idx : Fin slots.size) =>
        if acc.selection != .fresh then acc
        else if idx.val != activeIndex && isSlotReusable slots[idx.val] completedSeqId then
          { selection := .reusedIdle, slotIndex := idx.val }
        else acc) =
      (fun a (i : Fin slots.size) =>
        findReusedFoldStep slots activeIndex completedSeqId a (slots.size - slots.size + i.val)) := by
      funext a i
      simp only [Nat.sub_self, Nat.zero_add, findReusedFoldStep, i.isLt, ↓reduceDIte]
    rw [hfn]

def planDirectRingBounded (size aligned available cap : Nat) : DirectRingPlan :=
  Fin.foldl cap (fun acc idx =>
    let count := cap - idx.val
    if acc.slabs != 0 || count < 2 then
      acc
    else
      let packed := computePackedDirectRingLayout size count
      let bytes := ringPlanBytes packed aligned count
      if bytes ≤ available then
        { slabs := count, vaBytes := bytes, packed := packed }
      else
        acc)
    { slabs := 0, vaBytes := 0, packed := { packed := false, subStride := 0, totalBackingBytes := 0 } }

theorem planDirectRingBounded_eq_loop (size aligned available cap : Nat) :
    planDirectRingBounded size aligned available cap =
    planDirectRingLoop size aligned available cap := by
  let stepFn := fun (acc : DirectRingPlan) (count : Nat) =>
    if acc.slabs != 0 || count < 2 then
      acc
    else
      let packed := computePackedDirectRingLayout size count
      let bytes := ringPlanBytes packed aligned count
      if bytes ≤ available then
        { slabs := count, vaBytes := bytes, packed := packed }
      else
        acc
  have hkeep : ∀ (m top : Nat) (acc : DirectRingPlan), acc.slabs ≠ 0 →
      Fin.foldl m (fun a i => stepFn a (top - i.val)) acc = acc := by
    intro m
    induction m with
    | zero =>
      intro top acc _
      exact Fin.foldl_zero _ _
    | succ m ih =>
      intro top acc hne
      rw [Fin.foldl_succ]
      simp only [Fin.val_zero, Nat.sub_zero, stepFn, bne_iff_ne.mpr hne, Bool.true_or, ↓reduceIte]
      have hfn : (fun a (i : Fin m) => stepFn a (top - i.succ.val)) =
          (fun a (i : Fin m) => stepFn a ((top - 1) - i.val)) := by
        funext a i
        have : top - i.succ.val = (top - 1) - i.val := by simp [Fin.val_succ]; omega
        rw [this]
      rw [hfn]
      exact ih (top - 1) acc hne
  have hmain : ∀ (c : Nat),
      Fin.foldl c (fun a i => stepFn a (c - i.val))
        { slabs := 0, vaBytes := 0,
          packed := { packed := false, subStride := 0, totalBackingBytes := 0 } } =
      planDirectRingLoop size aligned available c := by
    intro c
    induction c with
    | zero =>
      rw [Fin.foldl_zero]
      simp [planDirectRingLoop]
    | succ c ih =>
      rw [Fin.foldl_succ]
      unfold planDirectRingLoop
      simp only [Fin.val_zero, Nat.sub_zero, Nat.add_sub_cancel, stepFn,
        bne_self_eq_false, Bool.false_or]
      have hfn : (fun a (i : Fin c) => stepFn a (c + 1 - i.succ.val)) =
          (fun a (i : Fin c) => stepFn a (c - i.val)) := by
        funext a i
        have : c + 1 - i.succ.val = c - i.val := by simp [Fin.val_succ]
        rw [this]
      by_cases hlt : c + 1 < 2
      · simp only [hlt, decide_true, ↓reduceIte]
        rw [hfn, ih]
        unfold planDirectRingLoop
        have hltC : c < 2 := by omega
        simp [hltC]
      · simp only [hlt, decide_false, Bool.false_eq_true, ↓reduceIte]
        rw [hfn]
        by_cases hfit :
            ringPlanBytes (computePackedDirectRingLayout size (c + 1)) aligned (c + 1) ≤ available
        · simp only [hfit, ↓reduceIte]
          exact hkeep c c { slabs := c + 1
                          , vaBytes := ringPlanBytes (computePackedDirectRingLayout size (c + 1)) aligned (c + 1)
                          , packed := computePackedDirectRingLayout size (c + 1) } (Nat.succ_ne_zero c)
        · simp only [hfit, ↓reduceIte]
          exact ih
  exact hmain cap

def planDirectRingExtracted (size available : Nat) : DirectRingPlan :=
  if size == 0 || size > kDirectRingMaxSize then
    { slabs := 0, vaBytes := 0, packed := { packed := false, subStride := 0, totalBackingBytes := 0 } }
  else
    let aligned := alignUpConst size kPackedDirectRingPageBytes
    planDirectRingBounded size aligned available (preferredDirectRingSlabs size)

def planDirectRingWithBudgetExtracted (size usedBytes budgetBytes : Nat) : DirectRingPlan :=
  if size == 0 || size > kDirectRingMaxSize then
    { slabs := 0, vaBytes := 0, packed := { packed := false, subStride := 0, totalBackingBytes := 0 } }
  else
    let avail := if usedBytes ≤ budgetBytes then budgetBytes - usedBytes else 0
    let aligned := alignUpConst size kPackedDirectRingPageBytes
    let cap := min (preferredDirectRingSlabs size) (directRingBudgetSlabCapForSize size usedBytes budgetBytes)
    planDirectRingBounded size aligned avail cap

theorem planDirectRingExtracted_eq (size available : Nat) :
    planDirectRingExtracted size available = planDirectRing size available := by
  unfold planDirectRingExtracted planDirectRing
  simp only [planDirectRingBounded_eq_loop]

theorem planDirectRingWithBudgetExtracted_eq (size usedBytes budgetBytes : Nat) :
    planDirectRingWithBudgetExtracted size usedBytes budgetBytes =
    planDirectRingWithBudget size usedBytes budgetBytes := by
  unfold planDirectRingWithBudgetExtracted planDirectRingWithBudget
  simp only [planDirectRingBounded_eq_loop]

/-- Bounded `Fin.foldl` variant of `computeRenameRingTrimCount` suitable for
    direct C++23 `for`-loop extraction (`R-VERIF-22.6`). Uses a pure `Nat`
    accumulator (`acc == step.val` while still trimming, locked `< step.val`
    once stopped) and proof-indexed `slots[i]'h` so `CppExtract.lean` emits no
    `Prod` or `GetElem!`. -/
def computeRenameRingTrimCountBounded
    (slots : Array RenameSlotMeta) (activeIndex directRingSlabCount completedSeqId : Nat)
    (minKeep : Nat := kRenameRingKeepMinSlots)
    (ttlSeqs : Nat := kRenameRingTrimTtlSeqs) : Nat :=
  if h : directRingSlabCount != 0 || slots.size ≤ minKeep then
    0
  else
    let count := slots.size - minKeep
    Fin.foldl count (fun (acc : Nat) (step : Fin count) =>
      if acc != step.val then
        acc
      else
        let i := slots.size - 1 - step.val
        let slotMeta := slots[i]'(by
          simp only [Bool.or_eq_true, bne_iff_ne, decide_eq_true_eq, not_or] at h
          have hstep : step.val < slots.size - minKeep := step.isLt
          omega)
        if i == activeIndex || slotMeta.replayResident ||
           slotMeta.lastUsedSeqId > completedSeqId ||
           completedSeqId - slotMeta.lastUsedSeqId < ttlSeqs then
          acc
        else
          acc + 1)
      0

private theorem trimFold_nat_stopped
    (slots : Array RenameSlotMeta) (activeIndex completedSeqId ttlSeqs : Nat)
    (m idx acc offset : Nat) (hle : idx ≤ slots.size) (hidx : m ≤ idx) (hlt : acc < offset) :
    Fin.foldl m (fun (st : Nat) (step : Fin m) =>
      if st != offset + step.val then st
      else
        if idx - 1 - step.val == activeIndex ||
           (slots[idx - 1 - step.val]'(by
             have hstep : step.val < m := step.isLt
             omega)).replayResident ||
           (slots[idx - 1 - step.val]'(by
             have hstep : step.val < m := step.isLt
             omega)).lastUsedSeqId > completedSeqId ||
           completedSeqId - (slots[idx - 1 - step.val]'(by
             have hstep : step.val < m := step.isLt
             omega)).lastUsedSeqId < ttlSeqs then
          st
        else
          st + 1) acc = acc := by
  induction m generalizing idx offset with
  | zero => exact Fin.foldl_zero _ _
  | succ m ih =>
    rw [Fin.foldl_succ]
    have hne : (acc != offset + (0 : Fin (m + 1)).val) = true := by
      simp only [Fin.val_zero, Nat.add_zero, bne_iff_ne]; omega
    simp only [hne, ↓reduceIte]
    have hfn :
        (fun (st : Nat) (step : Fin m) =>
          if st != offset + step.succ.val then st
          else
            if idx - 1 - step.succ.val == activeIndex ||
               (slots[idx - 1 - step.succ.val]'(by
                 have hstep : step.succ.val < m + 1 := step.succ.isLt
                 omega)).replayResident ||
               (slots[idx - 1 - step.succ.val]'(by
                 have hstep : step.succ.val < m + 1 := step.succ.isLt
                 omega)).lastUsedSeqId > completedSeqId ||
               completedSeqId - (slots[idx - 1 - step.succ.val]'(by
                 have hstep : step.succ.val < m + 1 := step.succ.isLt
                 omega)).lastUsedSeqId < ttlSeqs then
              st
            else
              st + 1) =
        (fun (st : Nat) (step : Fin m) =>
          if st != (offset + 1) + step.val then st
          else
            if (idx - 1) - 1 - step.val == activeIndex ||
               (slots[(idx - 1) - 1 - step.val]'(by
                 have hstep : step.val < m := step.isLt
                 omega)).replayResident ||
               (slots[(idx - 1) - 1 - step.val]'(by
                 have hstep : step.val < m := step.isLt
                 omega)).lastUsedSeqId > completedSeqId ||
               completedSeqId - (slots[(idx - 1) - 1 - step.val]'(by
                 have hstep : step.val < m := step.isLt
                 omega)).lastUsedSeqId < ttlSeqs then
              st
            else
              st + 1) := by
      funext st step
      have h1 : offset + step.succ.val = (offset + 1) + step.val := by
        simp [Fin.val_succ]; omega
      have h2 : idx - 1 - step.succ.val = (idx - 1) - 1 - step.val := by
        simp [Fin.val_succ]; omega
      simp only [h1, h2]
    rw [hfn]
    exact ih (idx - 1) (offset + 1) (by omega) (by omega) (by omega)

theorem computeRenameRingTrimCountBounded_eq
    (slots : Array RenameSlotMeta) (activeIndex directRingSlabCount completedSeqId minKeep ttlSeqs : Nat) :
    computeRenameRingTrimCountBounded slots activeIndex directRingSlabCount completedSeqId minKeep ttlSeqs =
    computeRenameRingTrimCount slots activeIndex directRingSlabCount completedSeqId minKeep ttlSeqs := by
  unfold computeRenameRingTrimCountBounded computeRenameRingTrimCount
  split
  · rfl
  · rename_i hcond
    have hmain : ∀ (m idx offset : Nat) (hEq : idx = minKeep + m) (hle : idx ≤ slots.size),
        Fin.foldl m (fun (st : Nat) (step : Fin m) =>
          if st != offset + step.val then st
          else
            if idx - 1 - step.val == activeIndex ||
               (slots[idx - 1 - step.val]'(by
                 have hstep : step.val < m := step.isLt
                 omega)).replayResident ||
               (slots[idx - 1 - step.val]'(by
                 have hstep : step.val < m := step.isLt
                 omega)).lastUsedSeqId > completedSeqId ||
               completedSeqId - (slots[idx - 1 - step.val]'(by
                 have hstep : step.val < m := step.isLt
                 omega)).lastUsedSeqId < ttlSeqs then
              st
            else
              st + 1) offset =
        trimLoop slots activeIndex completedSeqId minKeep ttlSeqs idx offset := by
      intro m
      induction m with
      | zero =>
        intro idx offset hEq _
        rw [Fin.foldl_zero]
        unfold trimLoop
        have hnotgt : ¬ (idx > minKeep) := by omega
        simp [hnotgt]
      | succ m ih =>
        intro idx offset hEq hle
        rw [Fin.foldl_succ]
        unfold trimLoop
        have hgt : idx > minKeep := by omega
        have hlt : idx - 1 < slots.size := by omega
        simp only [hgt, hlt, ↓reduceDIte, Fin.val_zero, Nat.add_zero, Nat.sub_zero,
          bne_self_eq_false, Bool.false_eq_true, ↓reduceIte]
        have hfn :
            (fun (st : Nat) (step : Fin m) =>
              if st != offset + step.succ.val then st
              else
                if idx - 1 - step.succ.val == activeIndex ||
                   (slots[idx - 1 - step.succ.val]'(by
                     have hstep : step.succ.val < m + 1 := step.succ.isLt
                     omega)).replayResident ||
                   (slots[idx - 1 - step.succ.val]'(by
                     have hstep : step.succ.val < m + 1 := step.succ.isLt
                     omega)).lastUsedSeqId > completedSeqId ||
                   completedSeqId - (slots[idx - 1 - step.succ.val]'(by
                     have hstep : step.succ.val < m + 1 := step.succ.isLt
                     omega)).lastUsedSeqId < ttlSeqs then
                  st
                else
                  st + 1) =
            (fun (st : Nat) (step : Fin m) =>
              if st != (offset + 1) + step.val then st
              else
                if (idx - 1) - 1 - step.val == activeIndex ||
                   (slots[(idx - 1) - 1 - step.val]'(by
                     have hstep : step.val < m := step.isLt
                     omega)).replayResident ||
                   (slots[(idx - 1) - 1 - step.val]'(by
                     have hstep : step.val < m := step.isLt
                     omega)).lastUsedSeqId > completedSeqId ||
                   completedSeqId - (slots[(idx - 1) - 1 - step.val]'(by
                     have hstep : step.val < m := step.isLt
                     omega)).lastUsedSeqId < ttlSeqs then
                  st
                else
                  st + 1) := by
          funext st step
          have h1 : offset + step.succ.val = (offset + 1) + step.val := by
            simp [Fin.val_succ]; omega
          have h2 : idx - 1 - step.succ.val = (idx - 1) - 1 - step.val := by
            simp [Fin.val_succ]; omega
          simp only [h1, h2]
        rw [hfn]
        by_cases hact : (idx - 1 == activeIndex) = true
        · simp only [hact, Bool.true_or, ↓reduceIte]
          exact trimFold_nat_stopped slots activeIndex completedSeqId ttlSeqs
            m (idx - 1) offset (offset + 1) (by omega) (by omega) (by omega)
        · have hactF : (idx - 1 == activeIndex) = false := by
            cases hv : (idx - 1 == activeIndex) <;> simp_all
          simp only [hactF, Bool.false_or, Bool.false_eq_true, ↓reduceIte]
          by_cases hrep : slots[idx - 1].replayResident = true
          · simp only [hrep, Bool.true_or, ↓reduceIte]
            exact trimFold_nat_stopped slots activeIndex completedSeqId ttlSeqs
              m (idx - 1) offset (offset + 1) (by omega) (by omega) (by omega)
          · have hrepF : slots[idx - 1].replayResident = false := by
              cases hv : slots[idx - 1].replayResident <;> simp_all
            simp only [hrepF, Bool.false_or]
            by_cases hseq : slots[idx - 1].lastUsedSeqId > completedSeqId
            · simp only [hseq, decide_true, Bool.true_or, ↓reduceIte]
              exact trimFold_nat_stopped slots activeIndex completedSeqId ttlSeqs
                m (idx - 1) offset (offset + 1) (by omega) (by omega) (by omega)
            · simp only [hseq, decide_false, Bool.false_or, Bool.false_eq_true, ↓reduceIte]
              by_cases httl : completedSeqId - slots[idx - 1].lastUsedSeqId < ttlSeqs
              · simp only [httl, decide_true, ↓reduceIte]
                exact trimFold_nat_stopped slots activeIndex completedSeqId ttlSeqs
                  m (idx - 1) offset (offset + 1) (by omega) (by omega) (by omega)
              · simp only [httl, decide_false, Bool.false_eq_true, ↓reduceIte]
                exact ih (idx - 1) (offset + 1) (by omega) (by omega)
    have h0 := hmain (slots.size - minKeep) slots.size 0 (by
      simp only [Bool.or_eq_true, bne_iff_ne, decide_eq_true_eq, not_or] at hcond
      omega) (Nat.le_refl _)
    simpa only [Nat.zero_add] using h0

end Dxmt9Rings.RenameRing
