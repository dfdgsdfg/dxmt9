import Dxmt9Semantics.PeEffectPlaneSemantics

/-!
  # PE Synchronization Boundary, Dual-Vtable Dispatch & ST Epoch Pinning
  (`F-REC-1.4`, `F-REC-1.6`, `F-REC-1.8`)
-/

namespace Dxmt9Semantics.PeRecorder

/-! ## F-REC-1.4: Single Top-Level ST/MT Synchronization Boundary (spec-proved)

Refines `F-REC-1.3` by proving that routing every public PE entry point
(`deviceOp`, `createOp`, `childOp`) through a single top-level boundary keeps
ST mode lock-free (`lockDepth = 0`), keeps MT mode strictly single-depth
(`lockDepth = 1`) on a non-recursive mutex, preserves `legacyGuardSatisfied`
without touching the leaf `resourceRegistryMutex_` depth, and refutes nested
internal re-acquisition. -/

inductive SyncBoundaryMode where
  | st
  | mt
  deriving DecidableEq, Repr

inductive CoreCallKind where
  | deviceOp
  | createOp
  | childOp
  deriving DecidableEq, Repr

structure SyncBoundaryState where
  mode : SyncBoundaryMode
  lockDepth : Nat
  reentryCount : Nat
  registryDepth : Nat
  topLevelActive : Bool
  deriving DecidableEq, Repr

def initSyncBoundary (mode : SyncBoundaryMode) : SyncBoundaryState :=
  { mode := mode
    lockDepth := 0
    reentryCount := 0
    registryDepth := 0
    topLevelActive := false }

def stepSyncEnter (s : SyncBoundaryState) (_k : CoreCallKind) : SyncBoundaryState :=
  if s.topLevelActive then
    { s with reentryCount := s.reentryCount + 1 }
  else
    match s.mode with
    | .st => { s with topLevelActive := true }
    | .mt => { s with topLevelActive := true, lockDepth := s.lockDepth + 1 }

def stepSyncLeave (s : SyncBoundaryState) : SyncBoundaryState :=
  if s.topLevelActive then
    match s.mode with
    | .st => { s with topLevelActive := false }
    | .mt => { s with topLevelActive := false, lockDepth := s.lockDepth - 1 }
  else
    s

def buggyInternalReacquire (s : SyncBoundaryState) : SyncBoundaryState :=
  match s.mode with
  | .st => { s with reentryCount := s.reentryCount + 1 }
  | .mt => { s with lockDepth := s.lockDepth + 1, reentryCount := s.reentryCount + 1 }

def legacyGuardSatisfied (s : SyncBoundaryState) : Bool :=
  match s.mode with
  | .st => s.lockDepth == 0 && s.reentryCount == 0
  | .mt =>
      if s.topLevelActive then
        s.lockDepth == 1 && s.reentryCount == 0
      else
        s.lockDepth == 0 && s.reentryCount == 0

theorem top_level_st_zero_lock_and_zero_reentry (k : CoreCallKind) :
    let s0 := initSyncBoundary .st
    let s1 := stepSyncEnter s0 k
    let s2 := stepSyncLeave s1
    s1.topLevelActive = true ∧
    s1.lockDepth = 0 ∧
    s1.reentryCount = 0 ∧
    s2 = s0 := by
  cases k <;> exact ⟨rfl, rfl, rfl, rfl⟩

theorem top_level_mt_exact_single_depth_no_reentry (k : CoreCallKind) :
    let s0 := initSyncBoundary .mt
    let s1 := stepSyncEnter s0 k
    let s2 := stepSyncLeave s1
    s1.topLevelActive = true ∧
    s1.lockDepth = 1 ∧
    s1.reentryCount = 0 ∧
    s2 = s0 := by
  cases k <;> exact ⟨rfl, rfl, rfl, rfl⟩

theorem top_level_boundary_refines_legacy_guard
    (mode : SyncBoundaryMode) (k : CoreCallKind) (reg : Nat) :
    let s0 := { initSyncBoundary mode with registryDepth := reg }
    let s1 := stepSyncEnter s0 k
    let s2 := stepSyncLeave s1
    legacyGuardSatisfied s0 = true ∧
    legacyGuardSatisfied s1 = true ∧
    legacyGuardSatisfied s2 = true ∧
    s1.registryDepth = reg ∧
    s2.registryDepth = reg := by
  cases mode <;> cases k <;> simp [initSyncBoundary, stepSyncEnter, stepSyncLeave,
    legacyGuardSatisfied]

theorem buggy_internal_core_reacquire_deadlocks_nonrecursive_refuted :
    let s1 := stepSyncEnter (initSyncBoundary .mt) .childOp
    let sBad := buggyInternalReacquire s1
    sBad.lockDepth = 2 ∧
    sBad.reentryCount = 1 ∧
    legacyGuardSatisfied sBad = false := by
  decide


/-! ## Cached Child Lock Mode (`F-REC-1.4`) -/

theorem child_cached_lock_mode_sound (mode : SyncBoundaryMode) :
    let lockRequired := mode == .mt
    let s0 := initSyncBoundary mode
    let s1 := stepSyncEnter s0 .childOp
    let s2 := stepSyncLeave s1
    legacyGuardSatisfied s0 = true ∧
    legacyGuardSatisfied s1 = true ∧
    legacyGuardSatisfied s2 = true ∧
    (lockRequired = false → s1.lockDepth = 0 ∧ s1.reentryCount = 0) ∧
    (lockRequired = true → s1.lockDepth = 1 ∧ s1.reentryCount = 0) := by
  cases mode <;> simp [initSyncBoundary, stepSyncEnter, stepSyncLeave, legacyGuardSatisfied]


/-! ## F-REC-1.6: Unified `PeVtableRegistry` & Immutable ST/MT Dual-Vtable Dispatch

Proves that construction-time immutable ST/MT vtable selection is a bijection
matching `SyncBoundaryMode`, keeps ST pure/payload hot entries within
`.textnv` (`effectAllowsTextNv = true`), preserves `F-REC-1.4`'s
`legacyGuardSatisfied` across device/create/child calls, guarantees monotonic
once-only publication in `PeVtableRegistry`, and refutes dispatching `stVtable`
under MT mode. -/

inductive VtableDispatchKind where
  | stVtable
  | mtVtable
  deriving DecidableEq, Repr

def selectDeviceVtable (mode : SyncBoundaryMode) : VtableDispatchKind :=
  match mode with
  | .st => .stVtable
  | .mt => .mtVtable

def vtableDispatchEffect (v : VtableDispatchKind) : PeMemoryEffect :=
  match v with
  | .stVtable => .ringPayload
  | .mtVtable => .concurrentRmw

def publishVtableSlot (cur next : Nat) : Nat :=
  if cur == 0 then next else cur

def vtableMatchesMode (mode : SyncBoundaryMode) (v : VtableDispatchKind) : Bool :=
  selectDeviceVtable mode == v

theorem dual_vtable_selection_bijection (m1 m2 : SyncBoundaryMode) :
    (selectDeviceVtable m1 = selectDeviceVtable m2 ↔ m1 = m2) ∧
    (∀ v : VtableDispatchKind, ∃ m : SyncBoundaryMode, selectDeviceVtable m = v) := by
  refine ⟨by cases m1 <;> cases m2 <;> decide, ?_⟩
  intro v
  cases v
  · exact ⟨.st, rfl⟩
  · exact ⟨.mt, rfl⟩

theorem dual_vtable_st_is_non_volatile :
    effectAllowsTextNv (vtableDispatchEffect (selectDeviceVtable .st)) = true ∧
    effectAllowsTextNv (vtableDispatchEffect (selectDeviceVtable .mt)) = false := by
  decide

theorem dual_vtable_dispatch_preserves_sync_boundary
    (mode : SyncBoundaryMode) (k : CoreCallKind) :
    let v := selectDeviceVtable mode
    let s0 := initSyncBoundary mode
    let s1 := stepSyncEnter s0 k
    let s2 := stepSyncLeave s1
    vtableMatchesMode mode v = true ∧
    legacyGuardSatisfied s0 = true ∧
    legacyGuardSatisfied s1 = true ∧
    legacyGuardSatisfied s2 = true ∧
    (v = .stVtable → s1.lockDepth = 0 ∧ s1.reentryCount = 0) ∧
    (v = .mtVtable → s1.lockDepth = 1 ∧ s1.reentryCount = 0) := by
  cases mode <;> cases k <;> simp [selectDeviceVtable, vtableMatchesMode, initSyncBoundary,
    stepSyncEnter, stepSyncLeave, legacyGuardSatisfied]

theorem vtable_registry_slot_monotonic (cur a b : Nat) (ha : a ≠ 0) :
    let s1 := publishVtableSlot 0 a
    let s2 := publishVtableSlot s1 b
    publishVtableSlot cur 0 = cur ∧
    s1 = a ∧
    s2 = s1 := by
  have hNe : (a == 0) = false := beq_false_of_ne ha
  refine ⟨?_, ?_, ?_⟩
  · by_cases h : cur = 0 <;> simp [publishVtableSlot, h]
  · simp [publishVtableSlot]
  · simp [publishVtableSlot, hNe]

theorem buggy_st_vtable_under_mt_mode_refuted :
    vtableMatchesMode .mt .stVtable = false ∧
    vtableMatchesMode .st .mtVtable = false ∧
    vtableDispatchEffect .stVtable ≠ vtableDispatchEffect .mtVtable := by
  decide


/-! ## F-REC-1.8: ST Epoch-Pinned Child Binding Non-Volatile Plane (`PeStBindingEpochPin`)

Models the single-threaded epoch-pinned child-binding cache (`PeStBindingPinCache`)
that executes warm rebinds and borrowed-slot null unbinds in `.textnv` with zero
atomics while preserving exact `privRefs(o) = pinBit(o) + directSlotCount(o)`
conservation, live-borrowed eviction protection, 31-bit epoch wraparound
isomorphism, and `drainAll` completeness. -/

def kStMaxEpoch : Nat := 0x7FFFFFFF
def kStWarmEpochs : Nat := 1

inductive StSlotOwnership where
  | empty
  | directOwned (obj : Nat)
  | borrowedPin (obj : Nat)
  deriving DecidableEq, Repr

structure StBindingPinState where
  slot : StSlotOwnership
  pinEpoch : Nat → Option Nat
  directCount : Nat → Nat
  privRefs : Nat → Nat
  currentEpoch : Nat
  maxNvEffect : PeMemoryEffect
  atomicOps : Nat

def stPinBit (pinEpoch : Nat → Option Nat) (o : Nat) : Nat :=
  if (pinEpoch o).isSome then 1 else 0

def stRefConserved (s : StBindingPinState) : Prop :=
  (∀ o, s.privRefs o = stPinBit s.pinEpoch o + s.directCount o) ∧
  (∀ o, s.slot = .borrowedPin o → (s.pinEpoch o).isSome = true)

def shouldEvictEpoch (closingEpoch stamp : Nat) : Bool :=
  decide (closingEpoch - stamp > kStWarmEpochs)

def remapEpochOnWrap (stamp : Nat) : Nat :=
  if stamp == kStMaxEpoch then 2
  else if stamp == kStMaxEpoch - 1 then 1
  else 0

def stepStBindPinnedHitNv (s : StBindingPinState) (obj : Nat) : StBindingPinState :=
  match s.slot with
  | .directOwned _ => s
  | .empty | .borrowedPin _ =>
      if (s.pinEpoch obj).isSome then
        { s with
            slot := .borrowedPin obj
            pinEpoch := fun o => if o == obj then some s.currentEpoch else s.pinEpoch o
            maxNvEffect := effectJoin s.maxNvEffect .ringPayload
            atomicOps := 0 }
      else
        s

def stepStUnbindBorrowedNv (s : StBindingPinState) : StBindingPinState :=
  match s.slot with
  | .borrowedPin _ =>
      { s with
          slot := .empty
          maxNvEffect := effectJoin s.maxNvEffect .ringPayload
          atomicOps := 0 }
  | .empty | .directOwned _ => s

def stepStBindPinMissSync (s : StBindingPinState) (obj : Nat) : StBindingPinState :=
  let (nextPin, nextPriv0, acqAtomics) :=
    if (s.pinEpoch obj).isSome then
      (fun o => if o == obj then some s.currentEpoch else s.pinEpoch o, s.privRefs, 0)
    else
      (fun o => if o == obj then some s.currentEpoch else s.pinEpoch o,
       fun o => if o == obj then s.privRefs o + 1 else s.privRefs o, 1)
  match s.slot with
  | .empty | .borrowedPin _ =>
      { s with
          slot := .borrowedPin obj
          pinEpoch := nextPin
          privRefs := nextPriv0
          atomicOps := acqAtomics }
  | .directOwned prev =>
      { s with
          slot := .borrowedPin obj
          pinEpoch := nextPin
          directCount := fun o => if o == prev then s.directCount o - 1 else s.directCount o
          privRefs := fun o => if o == prev then nextPriv0 o - 1 else nextPriv0 o
          atomicOps := acqAtomics + 1 }

def stepColdOverwriteSlotSync (s : StBindingPinState) (newObj : Nat) : StBindingPinState :=
  let decPrev := fun (f : Nat → Nat) =>
    match s.slot with
    | .directOwned prev => fun o => if o == prev then f o - 1 else f o
    | .empty | .borrowedPin _ => f
  let dc1 := decPrev s.directCount
  let pr1 := decPrev s.privRefs
  { s with
      slot := .directOwned newObj
      directCount := fun o => if o == newObj then dc1 o + 1 else dc1 o
      privRefs := fun o => if o == newObj then pr1 o + 1 else pr1 o
      atomicOps := match s.slot with | .directOwned _ => 2 | _ => 1 }

def stepEvictUnbound (s : StBindingPinState) : StBindingPinState :=
  let keep (o : Nat) : Bool := s.slot == .borrowedPin o
  let nextPin (o : Nat) : Option Nat := if keep o then s.pinEpoch o else none
  let nextPriv (o : Nat) : Nat :=
    if keep o || (s.pinEpoch o).isNone then s.privRefs o else s.privRefs o - 1
  { s with
      pinEpoch := nextPin
      privRefs := nextPriv }

def stepDrainAllAfterClear (s : StBindingPinState) : StBindingPinState :=
  let nextPriv (o : Nat) : Nat :=
    if (s.pinEpoch o).isSome then s.privRefs o - 1 else s.privRefs o
  { s with
      slot := .empty
      pinEpoch := fun _ => none
      directCount := fun _ => 0
      privRefs := nextPriv }

def buggyEvictBorrowedPin (s : StBindingPinState) (obj : Nat) : StBindingPinState :=
  { s with
      pinEpoch := fun o => if o == obj then none else s.pinEpoch o
      privRefs := fun o => if o == obj then s.privRefs o - 1 else s.privRefs o }

def buggyColdOverwriteReleasesBorrowed (s : StBindingPinState) (prev : Nat) : StBindingPinState :=
  { s with
      slot := .empty
      privRefs := fun o => if o == prev then s.privRefs o - 1 else s.privRefs o }

theorem st_binding_pin_ref_conservation (s : StBindingPinState) (obj : Nat)
    (hInv : stRefConserved s)
    (hDirPos : ∀ prev, s.slot = .directOwned prev → 0 < s.directCount prev) :
    stRefConserved (stepStBindPinnedHitNv s obj) ∧
    stRefConserved (stepStUnbindBorrowedNv s) ∧
    stRefConserved (stepStBindPinMissSync s obj) ∧
    stRefConserved (stepColdOverwriteSlotSync s obj) := by
  obtain ⟨hRefs, hBorrowed⟩ := hInv
  refine ⟨?_, ?_, ?_, ?_⟩
  · unfold stepStBindPinnedHitNv
    cases hSlot : s.slot with
    | directOwned prev => exact ⟨hRefs, hBorrowed⟩
    | empty =>
        by_cases hPin : (s.pinEpoch obj).isSome = true
        · simp only [hPin, ↓reduceIte, stRefConserved, stPinBit]
          refine ⟨fun o => ?_, fun o ho => ?_⟩
          · have h := hRefs o
            simp only [stPinBit] at h
            by_cases hEq : o = obj
            · subst hEq; simp [hPin] at h ⊢; exact h
            · simp [beq_false_of_ne hEq]; exact h
          · cases ho; simp
        · simp only [hPin, Bool.false_eq_true, ↓reduceIte]; exact ⟨hRefs, hBorrowed⟩
    | borrowedPin b =>
        by_cases hPin : (s.pinEpoch obj).isSome = true
        · simp only [hPin, ↓reduceIte, stRefConserved, stPinBit]
          refine ⟨fun o => ?_, fun o ho => ?_⟩
          · have h := hRefs o
            simp only [stPinBit] at h
            by_cases hEq : o = obj
            · subst hEq; simp [hPin] at h ⊢; exact h
            · simp [beq_false_of_ne hEq]; exact h
          · cases ho; simp
        · simp only [hPin, Bool.false_eq_true, ↓reduceIte]; exact ⟨hRefs, hBorrowed⟩
  · unfold stepStUnbindBorrowedNv
    cases hSlot : s.slot with
    | borrowedPin _ =>
        exact ⟨hRefs, by intro o ho; simp at ho⟩
    | empty => exact ⟨hRefs, hBorrowed⟩
    | directOwned _ => exact ⟨hRefs, hBorrowed⟩
  · unfold stepStBindPinMissSync
    cases hSlot : s.slot with
    | empty =>
        refine ⟨fun o => ?_, fun o ho => ?_⟩
        · have h := hRefs o
          simp only [stPinBit] at h ⊢
          by_cases hPin : (s.pinEpoch obj).isSome = true
          · simp only [hPin, ↓reduceIte]
            by_cases hEq : o = obj
            · subst hEq; simp [hPin] at h ⊢; exact h
            · simp [beq_false_of_ne hEq]; exact h
          · have hNone : (s.pinEpoch obj).isSome = false := by
              cases hh : (s.pinEpoch obj).isSome <;> simp_all
            simp only [hNone, Bool.false_eq_true, ↓reduceIte]
            by_cases hEq : o = obj
            · subst hEq; simp [hNone] at h ⊢; omega
            · simp [beq_false_of_ne hEq]; exact h
        · cases ho; by_cases hPin : (s.pinEpoch obj).isSome = true <;> simp [hPin]
    | borrowedPin _ =>
        refine ⟨fun o => ?_, fun o ho => ?_⟩
        · have h := hRefs o
          simp only [stPinBit] at h ⊢
          by_cases hPin : (s.pinEpoch obj).isSome = true
          · simp only [hPin, ↓reduceIte]
            by_cases hEq : o = obj
            · subst hEq; simp [hPin] at h ⊢; exact h
            · simp [beq_false_of_ne hEq]; exact h
          · have hNone : (s.pinEpoch obj).isSome = false := by
              cases hh : (s.pinEpoch obj).isSome <;> simp_all
            simp only [hNone, Bool.false_eq_true, ↓reduceIte]
            by_cases hEq : o = obj
            · subst hEq; simp [hNone] at h ⊢; omega
            · simp [beq_false_of_ne hEq]; exact h
        · cases ho; by_cases hPin : (s.pinEpoch obj).isSome = true <;> simp [hPin]
    | directOwned prev =>
        have hP : 0 < s.directCount prev := hDirPos prev hSlot
        refine ⟨fun o => ?_, fun o ho => ?_⟩
        · have h := hRefs o
          simp only [stPinBit] at h ⊢
          by_cases hPin : (s.pinEpoch obj).isSome = true
          · simp only [hPin, ↓reduceIte]
            by_cases hEqObj : o = obj <;> by_cases hEqPrev : o = prev
            · subst hEqObj; subst hEqPrev; simp [hPin] at h ⊢; omega
            · subst hEqObj; simp [hPin, beq_false_of_ne hEqPrev] at h ⊢; omega
            · subst hEqPrev; simp [beq_false_of_ne hEqObj] at h ⊢; omega
            · simp [beq_false_of_ne hEqObj, beq_false_of_ne hEqPrev]; exact h
          · have hNone : (s.pinEpoch obj).isSome = false := by
              cases hh : (s.pinEpoch obj).isSome <;> simp_all
            simp only [hNone, Bool.false_eq_true, ↓reduceIte]
            by_cases hEqObj : o = obj <;> by_cases hEqPrev : o = prev
            · subst hEqObj; subst hEqPrev; simp [hNone] at h ⊢; omega
            · subst hEqObj; simp [hNone, beq_false_of_ne hEqPrev] at h ⊢; omega
            · subst hEqPrev; simp [beq_false_of_ne hEqObj] at h ⊢; omega
            · simp [beq_false_of_ne hEqObj, beq_false_of_ne hEqPrev]; exact h
        · cases ho; by_cases hPin : (s.pinEpoch obj).isSome = true <;> simp [hPin]
  · unfold stepColdOverwriteSlotSync
    cases hSlot : s.slot with
    | empty =>
        refine ⟨fun o => ?_, fun o ho => by cases ho⟩
        have h := hRefs o
        by_cases hEq : o = obj
        · subst hEq; simp; omega
        · simp [beq_false_of_ne hEq]; exact h
    | borrowedPin _ =>
        refine ⟨fun o => ?_, fun o ho => by cases ho⟩
        have h := hRefs o
        by_cases hEq : o = obj
        · subst hEq; simp; omega
        · simp [beq_false_of_ne hEq]; exact h
    | directOwned prev =>
        have hP : 0 < s.directCount prev := hDirPos prev hSlot
        refine ⟨fun o => ?_, fun o ho => by cases ho⟩
        have h := hRefs o
        by_cases hEqObj : o = obj <;> by_cases hEqPrev : o = prev
        · subst hEqObj; subst hEqPrev; simp at h ⊢; omega
        · subst hEqObj; simp [beq_false_of_ne hEqPrev]; omega
        · subst hEqPrev; simp [beq_false_of_ne hEqObj] at h ⊢; omega
        · simp [beq_false_of_ne hEqObj, beq_false_of_ne hEqPrev]; exact h

theorem st_binding_pin_hit_is_textnv_zero_atomic
    (s : StBindingPinState) (obj : Nat)
    (hNv : effectAllowsTextNv s.maxNvEffect = true)
    (hZero : s.atomicOps = 0) :
    effectAllowsTextNv (stepStBindPinnedHitNv s obj).maxNvEffect = true ∧
    (stepStBindPinnedHitNv s obj).atomicOps = 0 ∧
    effectAllowsTextNv (stepStUnbindBorrowedNv s).maxNvEffect = true ∧
    (stepStUnbindBorrowedNv s).atomicOps = 0 := by
  have hJoin : effectAllowsTextNv (effectJoin s.maxNvEffect .ringPayload) = true := by
    have := (pe_effect_textnv_downward_closed s.maxNvEffect .ringPayload).1
    exact this.mp ⟨hNv, rfl⟩
  refine ⟨?_, ?_, ?_, ?_⟩
  · unfold stepStBindPinnedHitNv
    cases s.slot with
    | directOwned _ => exact hNv
    | empty | borrowedPin _ =>
        by_cases hPin : (s.pinEpoch obj).isSome = true <;> simp [hPin, hJoin, hNv]
  · unfold stepStBindPinnedHitNv
    cases s.slot with
    | directOwned _ => exact hZero
    | empty | borrowedPin _ =>
        by_cases hPin : (s.pinEpoch obj).isSome = true <;> simp [hPin, hZero]
  · unfold stepStUnbindBorrowedNv
    cases s.slot with
    | borrowedPin _ => exact hJoin
    | empty | directOwned _ => exact hNv
  · unfold stepStUnbindBorrowedNv
    cases s.slot with
    | borrowedPin _ => rfl
    | empty | directOwned _ => exact hZero

theorem st_binding_pin_epoch_wrap_isomorphic (stamp : Nat)
    (hLe : stamp ≤ kStMaxEpoch)
    (hSurv : shouldEvictEpoch kStMaxEpoch stamp = false) :
    shouldEvictEpoch 3 (remapEpochOnWrap stamp) = shouldEvictEpoch (kStMaxEpoch + 1) stamp ∧
    (remapEpochOnWrap stamp = 1 ∨ remapEpochOnWrap stamp = 2) := by
  unfold shouldEvictEpoch kStWarmEpochs kStMaxEpoch at *
  have hRange : stamp = 0x7FFFFFFF ∨ stamp = 0x7FFFFFFE := by
    simp only [decide_eq_false_iff_not, gt_iff_lt, Nat.not_lt] at hSurv
    omega
  rcases hRange with rfl | rfl <;> decide

theorem st_binding_pin_evict_never_drops_borrowed (s : StBindingPinState)
    (hInv : stRefConserved s)
    (hCleared : ∀ o, s.directCount o = 0) :
    (∀ o, s.slot = .borrowedPin o →
      ((stepEvictUnbound s).pinEpoch o).isSome = true ∧
      1 ≤ (stepEvictUnbound s).privRefs o) ∧
    (∀ o, (stepDrainAllAfterClear s).privRefs o = 0) := by
  obtain ⟨hRefs, hBorrowed⟩ := hInv
  refine ⟨?_, ?_⟩
  · intro o ho
    have hPin : (s.pinEpoch o).isSome = true := hBorrowed o ho
    have hR := hRefs o
    simp only [stPinBit, hPin, ↓reduceIte] at hR
    simp only [stepEvictUnbound, ho, beq_self_eq_true, ↓reduceIte, Bool.true_or, hPin, true_and]
    change 1 ≤ s.privRefs o
    omega
  · intro o
    have hR := hRefs o
    have hD := hCleared o
    simp only [stepDrainAllAfterClear, stPinBit, hD, Nat.add_zero] at hR ⊢
    by_cases hPin : (s.pinEpoch o).isSome = true <;> simp [hPin] at hR ⊢ <;> omega

theorem buggy_st_pin_evict_borrowed_or_double_release_refuted :
    let s0 : StBindingPinState := {
      slot := .borrowedPin 7
      pinEpoch := fun o => if o == 7 then some 1 else none
      directCount := fun _ => 0
      privRefs := fun o => if o == 7 then 1 else 0
      currentEpoch := 1
      maxNvEffect := .ringPayload
      atomicOps := 0
    }
    let sEvictBad := buggyEvictBorrowedPin s0 7
    let sRelBad := buggyColdOverwriteReleasesBorrowed s0 7
    (sEvictBad.pinEpoch 7).isSome = false ∧
    sEvictBad.slot = .borrowedPin 7 ∧
    sRelBad.privRefs 7 = 0 ∧
    stPinBit sRelBad.pinEpoch 7 + sRelBad.directCount 7 = 1 := by
  decide


end Dxmt9Semantics.PeRecorder
