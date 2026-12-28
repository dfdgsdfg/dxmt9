/-!
# D3D8 Wrapper Identity Cache & Inner D3D9 Refcount Conservation (`F-D3D8-1.4`)

Pure `Init`/`Std` formalization tracing to `R-D3D8-11.1`.
Models one canonical D3D8 wrapper slot attached to an inner D3D9 interface via
private data, proving exact inner D3D9 refcount conservation and cache coherence.
-/

namespace Dxmt9D3d8.WrapperCache

structure State where
  innerBaseRefs : Nat
  innerRefs : Nat
  extRefs : Nat
  wrapperAlive : Bool
  cached : Bool
  deriving DecidableEq, Repr

def init (baseRefs : Nat) : State :=
  { innerBaseRefs := baseRefs
  , innerRefs := baseRefs
  , extRefs := 0
  , wrapperAlive := false
  , cached := false
  }

def Inv (st : State) : Prop :=
  (st.wrapperAlive = true ↔ st.cached = true) ∧
  (st.wrapperAlive = true ↔ st.extRefs > 0) ∧
  st.innerRefs = st.innerBaseRefs + (if st.wrapperAlive then 1 else 0)

def wrapGet (st : State) : State :=
  if st.cached && st.wrapperAlive then
    { st with extRefs := st.extRefs + 1 }
  else
    { st with
      wrapperAlive := true
      cached := true
      extRefs := 1
      innerRefs := st.innerRefs + 1
    }

def addRef (st : State) : Option State :=
  if st.wrapperAlive && st.extRefs > 0 then
    some { st with extRefs := st.extRefs + 1 }
  else
    none

def release (st : State) : Option State :=
  if !st.wrapperAlive || st.extRefs == 0 then
    none
  else if st.extRefs == 1 then
    some { st with
      extRefs := 0
      wrapperAlive := false
      cached := false
      innerRefs := st.innerRefs - 1
    }
  else
    some { st with extRefs := st.extRefs - 1 }

/-- Negative control: forgets to clear cache on zero extRefs (use-after-free). -/
def buggyReleaseLeavesCache (st : State) : State :=
  if st.extRefs == 1 then
    { st with extRefs := 0, wrapperAlive := false, innerRefs := st.innerRefs - 1 }
  else
    st

/-- Negative control: releases inner D3D9 ref twice on destroy. -/
def buggyReleaseDoubleInner (st : State) : State :=
  if st.extRefs == 1 then
    { st with extRefs := 0, wrapperAlive := false, cached := false, innerRefs := st.innerRefs - 2 }
  else
    st

-- ============================================================================
-- Theorems (`F-D3D8-1.4`)
-- ============================================================================

theorem inv_init (baseRefs : Nat) : Inv (init baseRefs) := by
  simp [Inv, init]

theorem inv_preserved_wrapGet (st : State) (h : Inv st) : Inv (wrapGet st) := by
  rcases h with ⟨hcache, hext, href⟩
  unfold wrapGet
  cases hw : st.wrapperAlive <;> cases hc : st.cached <;> simp [hw, hc] at hcache hext href ⊢
  · simp [Inv, href]
  · simp [Inv, href]

theorem inv_preserved_addRef (st st' : State) (h : Inv st) (hr : addRef st = some st') :
    Inv st' := by
  rcases h with ⟨hcache, hext, href⟩
  unfold addRef at hr
  cases hw : st.wrapperAlive <;> simp [hw] at hr hcache hext href
  cases hz : st.extRefs with
  | zero => simp [hz] at hr
  | succ n =>
    simp [hz] at hr
    subst hr
    exact ⟨by simp [hcache], by simp, by simp [href]⟩

theorem inv_preserved_release (st st' : State) (h : Inv st) (hr : release st = some st') :
    Inv st' := by
  rcases h with ⟨hcache, hext, href⟩
  unfold release at hr
  cases hw : st.wrapperAlive <;> simp [hw] at hr hcache hext href
  cases hz : st.extRefs with
  | zero => simp [hz] at hr
  | succ n =>
    cases n with
    | zero =>
      simp [hz] at hr
      subst hr
      simp [Inv, href]
    | succ m =>
      simp [hz] at hr
      subst hr
      simp [Inv, hcache, href]

theorem cache_hit_always_alive (st : State) (h : Inv st) (hc : st.cached = true) :
    st.wrapperAlive = true ∧ st.extRefs > 0 := by
  have hw := h.1.mpr hc
  exact ⟨hw, h.2.1.mp hw⟩

theorem inner_refcount_conserved (st : State) (h : Inv st) :
    st.innerRefs = st.innerBaseRefs + (if st.wrapperAlive then 1 else 0) :=
  h.2.2

theorem buggy_release_controls_refuted :
    let st := wrapGet (init 2)
    (buggyReleaseLeavesCache st).cached = true ∧
    (buggyReleaseLeavesCache st).wrapperAlive = false ∧
    (buggyReleaseDoubleInner st).innerRefs = 1 := by
  decide

-- ============================================================================
-- Direct Ownership Adoption for Fresh `Create*` Objects (`F-D3D8-1.6`)
-- ============================================================================

def adoptNew (st : State) : State :=
  { st with
    wrapperAlive := true
    cached := true
    extRefs := 1
    innerRefs := st.innerRefs + 1
  }

/-- Negative control: `Create*` wrapper adds a redundant `AddRef` without releasing caller ref. -/
def buggyAdoptExtraAddRef (st : State) : State :=
  { st with
    wrapperAlive := true
    cached := true
    extRefs := 1
    innerRefs := st.innerRefs + 2
  }

def adoptNewOom (innerRefsAfterCreate : Nat) : Nat :=
  innerRefsAfterCreate - 1

theorem inv_preserved_adoptNew (st : State) (h : Inv st)
    (hw : st.wrapperAlive = false) (hc : st.cached = false) :
    Inv (adoptNew st) := by
  rcases h with ⟨_, _, href⟩
  simp [hw] at href
  have _ := hc
  simp [Inv, adoptNew, href]

theorem adoptNew_oom_releases_inner : adoptNewOom 1 = 0 := by
  decide

theorem buggy_adopt_extra_addref_violates_inv :
    ¬ Inv (buggyAdoptExtraAddRef (init 0)) := by
  simp [Inv, buggyAdoptExtraAddRef, init]

-- ============================================================================
-- Container-Pinned Implicit Surface Lifetime (`F-D3D8-1.4b`)
-- ============================================================================

structure PinnedState where
  innerBaseRefs : Nat
  innerRefs : Nat
  extRefs : Nat
  wrapperAlive : Bool
  cached : Bool
  pinned : Bool
  deriving DecidableEq, Repr

def PinnedInv (st : PinnedState) : Prop :=
  (st.wrapperAlive = true ↔ st.cached = true) ∧
  (st.pinned = true → st.wrapperAlive = true) ∧
  (st.wrapperAlive = true ↔ (st.extRefs > 0 ∨ st.pinned = true)) ∧
  st.innerRefs = st.innerBaseRefs + (if st.extRefs > 0 then 1 else 0)

def pinnedInit (baseRefs : Nat) : PinnedState :=
  { innerBaseRefs := baseRefs
  , innerRefs := baseRefs
  , extRefs := 0
  , wrapperAlive := false
  , cached := false
  , pinned := false
  }

def pinnedWrapGet (st : PinnedState) : PinnedState :=
  if st.cached && st.wrapperAlive then
    if st.extRefs == 0 then
      { st with extRefs := 1, innerRefs := st.innerRefs + 1 }
    else
      { st with extRefs := st.extRefs + 1 }
  else
    { st with
      wrapperAlive := true
      cached := true
      pinned := true
      extRefs := 1
      innerRefs := st.innerRefs + 1
    }

def pinnedAddRef (st : PinnedState) : Option PinnedState :=
  if !st.wrapperAlive then
    none
  else if st.extRefs == 0 then
    some { st with extRefs := 1, innerRefs := st.innerRefs + 1 }
  else
    some { st with extRefs := st.extRefs + 1 }

def pinnedRelease (st : PinnedState) : Option PinnedState :=
  if !st.wrapperAlive then
    none
  else if st.extRefs == 0 then
    some st
  else if st.extRefs == 1 then
    if st.pinned then
      some { st with extRefs := 0, innerRefs := st.innerRefs - 1 }
    else
      some { st with
        extRefs := 0
        wrapperAlive := false
        cached := false
        innerRefs := st.innerRefs - 1
      }
  else
    some { st with extRefs := st.extRefs - 1 }

def pinnedUnpin (st : PinnedState) : PinnedState :=
  if !st.pinned then
    st
  else if st.extRefs == 0 then
    { st with pinned := false, wrapperAlive := false, cached := false }
  else
    { st with pinned := false }

/-- Negative control: deletes a pinned surface immediately when `extRefs` hits 0. -/
def buggyPinnedReleaseDeletesAtZero (st : PinnedState) : PinnedState :=
  if st.extRefs == 1 then
    { st with
      extRefs := 0
      wrapperAlive := false
      cached := false
      innerRefs := st.innerRefs - 1
    }
  else
    st

/-- Negative control: retains inner D3D9 ref when pinned `extRefs` hits 0, blocking `Reset()`. -/
def buggyPinnedReleaseKeepsInnerRef (st : PinnedState) : PinnedState :=
  if st.extRefs == 1 then
    { st with extRefs := 0 }
  else
    st

theorem pinnedInv_init (baseRefs : Nat) : PinnedInv (pinnedInit baseRefs) := by
  simp [PinnedInv, pinnedInit]

theorem pinnedInv_preserved_wrapGet (st : PinnedState) (h : PinnedInv st) :
    PinnedInv (pinnedWrapGet st) := by
  rcases h with ⟨hcache, hpinned, halive, href⟩
  unfold pinnedWrapGet
  cases hw : st.wrapperAlive <;> cases hc : st.cached <;> simp [hw, hc] at hcache hpinned halive href ⊢
  · cases hz : st.extRefs with
    | zero =>
      simp [hz] at href
      simp [PinnedInv, href]
    | succ n =>
      simp [hz] at halive
  · cases hz : st.extRefs with
    | zero =>
      simp [hz] at href
      simp [PinnedInv, href]
    | succ n =>
      simp [PinnedInv, hz, href]

theorem pinnedInv_preserved_addRef (st st' : PinnedState) (h : PinnedInv st)
    (hr : pinnedAddRef st = some st') : PinnedInv st' := by
  rcases h with ⟨hcache, hpinned, halive, href⟩
  unfold pinnedAddRef at hr
  cases hw : st.wrapperAlive <;> simp [hw] at hr hcache hpinned halive href
  cases hz : st.extRefs with
  | zero =>
    simp [hz] at hr href
    subst hr
    simp [PinnedInv, hcache, href]
  | succ n =>
    simp [hz] at hr href
    subst hr
    simp [PinnedInv, hcache, href]

theorem pinnedInv_preserved_release (st st' : PinnedState) (h : PinnedInv st)
    (hr : pinnedRelease st = some st') : PinnedInv st' := by
  rcases h with ⟨hcache, hpinned, halive, href⟩
  unfold pinnedRelease at hr
  cases hw : st.wrapperAlive <;> simp [hw] at hr hcache hpinned halive href
  cases hz : st.extRefs with
  | zero =>
    simp [hz] at hr
    subst hr
    simp [PinnedInv, hcache, hw, halive, href]
  | succ n =>
    cases n with
    | zero =>
      cases hp : st.pinned <;> simp [hz, hp] at hr href
      · subst hr
        simp [PinnedInv, href]
      · subst hr
        simp [PinnedInv, hcache, href]
    | succ m =>
      simp [hz] at hr href
      subst hr
      simp [PinnedInv, hcache, href]

theorem pinnedInv_preserved_unpin (st : PinnedState) (h : PinnedInv st) :
    PinnedInv (pinnedUnpin st) := by
  rcases h with ⟨hcache, hpinned, halive, href⟩
  unfold pinnedUnpin
  cases hp : st.pinned <;> simp [hp] at hpinned halive ⊢
  · exact ⟨hcache, by simp [hp], by simp [hp, halive], href⟩
  · cases hz : st.extRefs with
    | zero =>
      simp [hz] at href
      simp [PinnedInv, href]
    | succ n =>
      simp [PinnedInv, hz, hpinned, hcache.mp hpinned, href]

theorem pinned_release_zero_keeps_alive_and_frees_inner (baseRefs : Nat) :
    let st1 := pinnedWrapGet (pinnedInit baseRefs)
    ∃ st2, pinnedRelease st1 = some st2 ∧
      st2.wrapperAlive = true ∧ st2.cached = true ∧
      st2.extRefs = 0 ∧ st2.innerRefs = baseRefs := by
  refine ⟨{ innerBaseRefs := baseRefs, innerRefs := baseRefs, extRefs := 0,
            wrapperAlive := true, cached := true, pinned := true }, ?_, rfl, rfl, rfl, rfl⟩
  simp [pinnedWrapGet, pinnedInit, pinnedRelease]

theorem pinned_unpin_after_zero_reclaims_all (baseRefs : Nat) :
    let st2 : PinnedState :=
      { innerBaseRefs := baseRefs, innerRefs := baseRefs, extRefs := 0,
        wrapperAlive := true, cached := true, pinned := true }
    let st3 := pinnedUnpin st2
    st3.wrapperAlive = false ∧ st3.cached = false ∧
    st3.pinned = false ∧ st3.innerRefs = baseRefs := by
  simp [pinnedUnpin]

theorem buggy_pinned_controls_violate_inv :
    let st := pinnedWrapGet (pinnedInit 1)
    ¬ PinnedInv (buggyPinnedReleaseDeletesAtZero st) ∧
    ¬ PinnedInv (buggyPinnedReleaseKeepsInnerRef st) := by
  simp [PinnedInv, buggyPinnedReleaseDeletesAtZero, buggyPinnedReleaseKeepsInnerRef,
    pinnedWrapGet, pinnedInit]

end Dxmt9D3d8.WrapperCache
