/-
  Dxmt9Rings/UmaConstRing.lean
  Unbounded parametric formalization and proofs for the UMA Constant & UP Ring
  (src/d3d9/wire/d3d9_uma_const_ring.hpp).
  Requirement: R-VERIF-10.5.

  Exclusions (R-VERIF-10.9): does not prove Metal buffer GPU memory coherence
  or shader uniform byte layout.
-/

namespace Dxmt9Rings.UmaConstRing

def kVsBankCount : Nat := 11
def kVsSubBankCount : Nat := 4
def kVsSubBankRegs : Nat := 8
def kCoarseBankRegs : Nat := 32
def kPsBankCount : Nat := 7
def kFlatBank : Nat := 0xffff
def kVsFlatRegs : Nat := 256
def kPsFlatRegs : Nat := 224
def kAlign : Nat := 256
def kMinCapacity : Nat := 4096

def isPow2 (n : Nat) : Bool :=
  n != 0 && (n &&& (n - 1)) == 0

def capacityValid (cap : Nat) : Bool :=
  cap >= kMinCapacity && isPow2 cap && (cap % kAlign == 0)

def bankCount (stage : Nat) : Nat :=
  if stage == 0 then kVsBankCount else if stage == 1 then kPsBankCount else 0

def bankStartReg (stage bank : Nat) : Nat :=
  if bank == kFlatBank then 0
  else if stage == 0 then
    if bank < kVsSubBankCount then bank * kVsSubBankRegs
    else (bank - 3) * kCoarseBankRegs
  else bank * kCoarseBankRegs

def bankRegCount (stage bank : Nat) : Nat :=
  if bank == kFlatBank then
    if stage == 0 then kVsFlatRegs else if stage == 1 then kPsFlatRegs else 0
  else if stage == 0 then
    if bank < kVsSubBankCount then kVsSubBankRegs else kCoarseBankRegs
  else kCoarseBankRegs

def bankForReg (stage reg : Nat) : Nat :=
  if stage == 0 then
    if reg < 32 then reg / 8 else 3 + reg / 32
  else
    reg / 32

def bankValid (stage bank regCount : Nat) : Bool :=
  if stage > 1 then false
  else if bank == kFlatBank then regCount == bankRegCount stage bank
  else if bank >= bankCount stage then false
  else regCount == bankRegCount stage bank

def shouldPromoteStaticUmaBank (highWaterCursor bankCursor capacity : Nat) : Bool :=
  if capacity == 0 || highWaterCursor <= bankCursor then false
  else (highWaterCursor - bankCursor) >= (capacity / 4)

structure UmaUpLayout where
  indexOffset : Nat := 0
  span : Nat := 0
  deriving DecidableEq, Repr

def alignUp (v a : Nat) : Nat :=
  if a == 0 then v else ((v + a - 1) / a) * a

def umaUpLayout (vertexBytes indexBytes : Nat) : UmaUpLayout :=
  if vertexBytes == 0 then {}
  else
    let off := alignUp vertexBytes 16
    let sp := alignUp (off + indexBytes) kAlign
    { indexOffset := off, span := sp }

def umaUpFits (l : UmaUpLayout) (cursor cap : Nat) : Bool :=
  l.span != 0 && capacityValid cap && l.span <= cap &&
  cursor % kAlign == 0 && cursor % cap + l.span <= cap

def umaUpLive (l : UmaUpLayout) (cursor cap completed published : Nat) : Bool :=
  umaUpFits l cursor cap && completed <= cursor && cursor + l.span <= published &&
  published - completed <= cap

structure AllocResult where
  ok : Bool := false
  cursor : Nat := 0
  physOffset : Nat := 0
  alignedBytes : Nat := 0
  deriving DecidableEq, Repr

structure Allocator where
  writeCursor : Nat := 0
  cachedCompleted : Nat := 0
  capacity : Nat := 0
  deriving DecidableEq, Repr

def umaAllocCandidate (writeCursor capacity alignedBytes : Nat) : Nat :=
  let phys := writeCursor % capacity
  if alignedBytes > capacity - phys then
    writeCursor + (capacity - phys)
  else
    writeCursor

def tryAllocate (a : Allocator) (alignedBytes gpuCompleted : Nat) : Allocator × AllocResult :=
  if !capacityValid a.capacity || alignedBytes == 0 || alignedBytes % kAlign != 0 ||
     alignedBytes > a.capacity then
    (a, {})
  else
    let cand := umaAllocCandidate a.writeCursor a.capacity alignedBytes
    if a.writeCursor < gpuCompleted then
      (a, {})
    else if (cand + alignedBytes) - gpuCompleted > a.capacity then
      (a, {})
    else
      ({ a with writeCursor := cand + alignedBytes },
       { ok := true, cursor := cand, physOffset := cand % a.capacity, alignedBytes := alignedBytes })

theorem alignUp_ge_and_mod {v a : Nat} (ha : a > 0) :
    v ≤ alignUp v a ∧ alignUp v a % a = 0 := by
  unfold alignUp
  have hne : (a == 0) = false := by simp; omega
  rw [hne]
  simp only [Bool.false_eq_true, ↓reduceIte]
  refine ⟨?_, Nat.mul_mod_left _ _⟩
  have hdiv := Nat.div_add_mod (v + a - 1) a
  have hmod : (v + a - 1) % a < a := Nat.mod_lt _ ha
  have hcomm : (v + a - 1) / a * a = a * ((v + a - 1) / a) := Nat.mul_comm _ _
  omega

/-- Every accepted UMA constant ring allocation is 256B-aligned, non-straddling, and GPU-waterline safe. -/
theorem umaAlloc_aligned_waterline_safe {a a' : Allocator} {alignedBytes gpuCompleted : Nat}
    {r : AllocResult}
    (hWriteAligned : a.writeCursor % kAlign = 0)
    (h : tryAllocate a alignedBytes gpuCompleted = (a', r))
    (hok : r.ok = true) :
    a.capacity > 0 ∧
    r.cursor % kAlign = 0 ∧
    a'.writeCursor % kAlign = 0 ∧
    r.physOffset = r.cursor % a.capacity ∧
    r.physOffset + alignedBytes ≤ a.capacity ∧
    r.cursor + alignedBytes = a'.writeCursor ∧
    a'.writeCursor - gpuCompleted ≤ a.capacity := by
  unfold tryAllocate at h
  split at h
  · injection h with _ hr; subst hr; simp at hok
  · rename_i hValid
    simp only [Bool.or_eq_true, Bool.not_eq_true', bne_iff_ne, beq_iff_eq, decide_eq_true_eq,
               not_or] at hValid
    have hCapValid : capacityValid a.capacity = true := by
      cases hcv : capacityValid a.capacity
      · exact absurd hcv hValid.1.1.1
      · rfl
    have hCapParts : a.capacity ≥ kMinCapacity ∧ a.capacity % kAlign = 0 := by
      unfold capacityValid at hCapValid
      simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hCapValid
      exact ⟨hCapValid.1.1, hCapValid.2⟩
    have hCapPos : a.capacity > 0 := by unfold kMinCapacity at hCapParts; omega
    have hSzMod : alignedBytes % kAlign = 0 := Classical.byContradiction hValid.1.2
    have hSzLe : alignedBytes ≤ a.capacity := by omega
    dsimp only at h
    split at h
    · injection h with _ hr; subst hr; simp at hok
    · split at h
      · injection h with _ hr; subst hr; simp at hok
      · rename_i _hGe hLe
        injection h with ha hr
        subst ha; subst hr
        have hCandMod : umaAllocCandidate a.writeCursor a.capacity alignedBytes % kAlign = 0 := by
          unfold umaAllocCandidate; dsimp only
          split
          · have hdvd : kAlign ∣ a.capacity := Nat.dvd_of_mod_eq_zero hCapParts.2
            have hq : a.writeCursor + (a.capacity - a.writeCursor % a.capacity) =
                a.capacity * (a.writeCursor / a.capacity + 1) := by
              have hdiv := Nat.div_add_mod a.writeCursor a.capacity
              have hlt := Nat.mod_lt a.writeCursor hCapPos
              rw [Nat.mul_add, Nat.mul_one]; omega
            rw [hq]
            exact Nat.mod_eq_zero_of_dvd (Nat.dvd_trans hdvd (Nat.dvd_mul_right _ _))
          · exact hWriteAligned
        have hNoStraddle :
            umaAllocCandidate a.writeCursor a.capacity alignedBytes % a.capacity + alignedBytes ≤ a.capacity := by
          unfold umaAllocCandidate; dsimp only
          split
          · have hq : a.writeCursor + (a.capacity - a.writeCursor % a.capacity) =
                a.capacity * (a.writeCursor / a.capacity + 1) := by
              have hdiv := Nat.div_add_mod a.writeCursor a.capacity
              have hlt := Nat.mod_lt a.writeCursor hCapPos
              rw [Nat.mul_add, Nat.mul_one]; omega
            rw [hq, Nat.mul_mod_right]; omega
          · omega
        have hNextMod :
            (umaAllocCandidate a.writeCursor a.capacity alignedBytes + alignedBytes) % kAlign = 0 := by
          rw [Nat.add_mod, hCandMod, hSzMod]; rfl
        exact ⟨hCapPos, hCandMod, hNextMod, rfl, hNoStraddle, rfl, by dsimp only; omega⟩

theorem umaUpLayout_aligned {vb ib : Nat} (hvb : vb > 0) :
    let l := umaUpLayout vb ib
    vb ≤ l.indexOffset ∧ l.indexOffset % 16 = 0 ∧
    l.indexOffset + ib ≤ l.span ∧ l.span % kAlign = 0 ∧ l.span > 0 := by
  unfold umaUpLayout
  have hne : (vb == 0) = false := by simp; omega
  rw [hne]
  simp only [Bool.false_eq_true, ↓reduceIte]
  have h1 := alignUp_ge_and_mod (v := vb) (a := 16) (by omega)
  have h2 := alignUp_ge_and_mod (v := alignUp vb 16 + ib) (a := kAlign) (by unfold kAlign; omega)
  exact ⟨h1.1, h1.2, h2.1, h2.2, by omega⟩

theorem umaUpLive_sound {l : UmaUpLayout} {cursor cap completed published : Nat}
    (h : umaUpLive l cursor cap completed published = true) :
    cursor % kAlign = 0 ∧
    cursor % cap + l.span ≤ cap ∧
    completed ≤ cursor ∧
    cursor + l.span ≤ published ∧
    published - completed ≤ cap := by
  unfold umaUpLive umaUpFits at h
  simp only [Bool.and_eq_true, bne_iff_ne, beq_iff_eq, decide_eq_true_eq] at h
  exact ⟨h.1.1.1.1.2, h.1.1.1.2, h.1.1.2, h.1.2, h.2⟩

/-- Complete partition proof for VS (256 regs across 11 banks) and PS (224 regs across 7 banks). -/
theorem vs_bank_partition_complete {r : Nat} (hr : r < 256) :
    let b := bankForReg 0 r
    b < kVsBankCount ∧
    bankStartReg 0 b ≤ r ∧
    r < bankStartReg 0 b + bankRegCount 0 b := by
  unfold bankForReg bankStartReg bankRegCount kVsBankCount kVsSubBankCount kVsSubBankRegs
         kCoarseBankRegs kFlatBank
  by_cases hlt : r < 32
  · have hnotFlat : ¬(r / 8 = 65535) := by omega
    have hsub : r / 8 < 4 := by omega
    simp [hlt, hnotFlat, hsub]; omega
  · simp [hlt]
    have hnotFlat : ¬(3 + r / 32 = 65535) := by omega
    have hnotSub : ¬(3 + r / 32 < 4) := by omega
    simp [hnotFlat, hnotSub]; omega

theorem ps_bank_partition_complete {r : Nat} (hr : r < 224) :
    let b := bankForReg 1 r
    b < kPsBankCount ∧
    bankStartReg 1 b ≤ r ∧
    r < bankStartReg 1 b + bankRegCount 1 b := by
  unfold bankForReg bankStartReg bankRegCount kPsBankCount kCoarseBankRegs kFlatBank
  simp only [beq_self_eq_true, ↓reduceIte]
  have hnotFlat : ¬(r / 32 = 65535) := by omega
  simp [hnotFlat]; omega

theorem vs_banks_pairwise_disjoint {b1 b2 : Nat}
    (hb1 : b1 < kVsBankCount) (hb2 : b2 < kVsBankCount) (hlt : b1 < b2) :
    bankStartReg 0 b1 + bankRegCount 0 b1 ≤ bankStartReg 0 b2 := by
  unfold bankStartReg bankRegCount kVsBankCount kVsSubBankCount kVsSubBankRegs
         kCoarseBankRegs kFlatBank at *
  have h1 : ¬(b1 = 65535) := by omega
  have h2 : ¬(b2 = 65535) := by omega
  simp only [beq_iff_eq, h1, h2, ↓reduceIte, beq_self_eq_true]
  split <;> split <;> omega

theorem ps_banks_pairwise_disjoint {b1 b2 : Nat}
    (hb1 : b1 < kPsBankCount) (hb2 : b2 < kPsBankCount) (hlt : b1 < b2) :
    bankStartReg 1 b1 + bankRegCount 1 b1 ≤ bankStartReg 1 b2 := by
  unfold bankStartReg bankRegCount kPsBankCount kCoarseBankRegs kFlatBank at *
  have h1 : ¬(b1 = 65535) := by omega
  have h2 : ¬(b2 = 65535) := by omega
  simp only [beq_iff_eq, h1, h2, Nat.one_ne_zero, ↓reduceIte]
  omega

/-- If static bank promotion has not triggered, the pinned distance stays strictly below capacity/4. -/
theorem static_bank_promotion_bounds_pin {hw bank cap : Nat}
    (hCap : cap ≥ 4) (hNoPromote : shouldPromoteStaticUmaBank hw bank cap = false) :
    hw - bank < cap / 4 := by
  unfold shouldPromoteStaticUmaBank at hNoPromote
  split at hNoPromote
  · rename_i h
    simp only [Bool.or_eq_true, beq_iff_eq, decide_eq_true_eq] at h
    omega
  · simp only [decide_eq_false_iff_not] at hNoPromote
    omega

def u64Max : Nat := 18446744073709551615

/-- Overflow-checked scalar `UmaUpLayout::fits` kernel for C++23 `uint64_t` extraction. -/
def umaUpFitsFlat (span cursor cap : Nat) : Bool :=
  span != 0 && capacityValid cap && span <= cap &&
  cursor % kAlign == 0 && cursor <= u64Max - span && cursor % cap <= cap - span

/-- Overflow-checked scalar `UmaUpLayout::live` kernel for C++23 `uint64_t` extraction. -/
def umaUpLiveFlat (span cursor cap completed published : Nat) : Bool :=
  umaUpFitsFlat span cursor cap && completed <= cursor &&
  cursor + span <= published && published - completed <= cap

theorem umaUpFitsFlat_eq_umaUpFits (l : UmaUpLayout) (cursor cap : Nat)
    (hNoOv : cursor + l.span ≤ u64Max) :
    umaUpFitsFlat l.span cursor cap = umaUpFits l cursor cap := by
  unfold umaUpFitsFlat umaUpFits
  have hle : cursor ≤ u64Max - l.span := by omega
  by_cases hsp : l.span ≤ cap
  · have hiff : (cursor % cap ≤ cap - l.span) ↔ (cursor % cap + l.span ≤ cap) := by omega
    simp [hle, hiff]
  · simp [hle, hsp]

theorem umaUpLiveFlat_eq_umaUpLive (l : UmaUpLayout) (cursor cap completed published : Nat)
    (hNoOv : cursor + l.span ≤ u64Max) :
    umaUpLiveFlat l.span cursor cap completed published = umaUpLive l cursor cap completed published := by
  unfold umaUpLiveFlat umaUpLive
  rw [umaUpFitsFlat_eq_umaUpFits l cursor cap hNoOv]

end Dxmt9Rings.UmaConstRing
