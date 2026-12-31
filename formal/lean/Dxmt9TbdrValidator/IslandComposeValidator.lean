import Dxmt9TbdrValidator.TbdrLang

/-!
# Certified Validator for Island Composition & Carried Hints (`Dxmt9TbdrValidator.IslandComposeValidator`)

Independently checks `ISLAND_COMPOSE_TRACE_V1`:
1. `subpassReplayBlockerOrd` (query islands > UMA-without-ring > none)
2. `carriedHintsCloseMask` (only when `passOpen && openedPasses == 0 && hintsValid`)
3. `mergedFusionDsDiscardMask` & post-chain color liveness under hoisted inverted tails
-/

namespace Dxmt9TbdrValidator

structure IslandComposeTrace where
  hasPrefixQuery : Bool := false
  hasUmaBank : Bool := false
  hasUmaRing : Bool := false
  claimedBlockerOrd : Nat := 0
  passOpen : Bool := false
  openedPasses : Nat := 0
  hintsValid : Bool := false
  explicitDs : Nat := 0
  hintDs : Nat := 0
  pendingDs : Nat := 0
  claimedDs : Nat := 0
  explicitColor : Nat := 0
  hintColor : Nat := 0
  pendingColor : Nat := 0
  claimedColor : Nat := 0
  islandLen : Nat := 0
  pos : Nat := 0
  chainLen : Nat := 0
  candOrig : Nat := 0
  evDsDiscardMask : Nat := 0
  order : List Nat := []
  baseLiveFlags : List Bool := []
  claimedLiveFlags : List Bool := []
  claimedHasInvertedTail : Bool := false
  claimedMergedDsDiscardMask : Nat := 0
  deriving Repr, DecidableEq, Inhabited

def expectedBlockerOrd (hasPrefixQ hasUmaBank hasUmaRing : Bool) : Nat :=
  if hasPrefixQ then 1
  else if hasUmaBank && !hasUmaRing then 2
  else 0

def expectedCarriedMask (passOpen : Bool) (openedPasses : Nat) (hintsValid : Bool)
    (explicitMask hintMask pendingMask : Nat) : Nat :=
  if passOpen && openedPasses == 0 && hintsValid then
    explicitMask ||| (hintMask &&& pendingMask)
  else
    explicitMask

def maxOrigInSlice (order : List Nat) (pos chainLen : Nat) : Nat :=
  ((order.drop pos).take chainLen).foldl Nat.max 0

def computeHasInvertedTail (order : List Nat) (pos chainLen : Nat) : Bool :=
  let maxOrig := maxOrigInSlice order pos chainLen
  (order.drop (pos + chainLen)).any (fun orig => orig < maxOrig)

def expectedMergedDsDiscardMask (hasInvertedTail : Bool) (evMask : Nat) : Nat :=
  if hasInvertedTail then 0 else evMask

def checkLiveFlagsMatch (invTail : Bool) (bases claimed : List Bool) : Bool :=
  bases.length == claimed.length &&
  (bases.zip claimed).all (fun (b, c) => c == (invTail || b))

def validateIslandComposeWithReason (tr : IslandComposeTrace) : Except String Unit := do
  let expBlk := expectedBlockerOrd tr.hasPrefixQuery tr.hasUmaBank tr.hasUmaRing
  if tr.claimedBlockerOrd != expBlk then
    throw s!"island_compose: blocker mismatch (expected {expBlk}, got {tr.claimedBlockerOrd})"
  let expDs := expectedCarriedMask tr.passOpen tr.openedPasses tr.hintsValid
    tr.explicitDs tr.hintDs tr.pendingDs
  if tr.claimedDs != expDs then
    throw s!"island_compose: carried DS mismatch (expected {expDs}, got {tr.claimedDs})"
  let expCol := expectedCarriedMask tr.passOpen tr.openedPasses tr.hintsValid
    tr.explicitColor tr.hintColor tr.pendingColor
  if tr.claimedColor != expCol then
    throw s!"island_compose: carried color mismatch (expected {expCol}, got {tr.claimedColor})"
  if tr.order.length != tr.islandLen then
    throw s!"island_compose: order length mismatch ({tr.order.length} != {tr.islandLen})"
  if tr.pos + tr.chainLen > tr.islandLen then
    throw s!"island_compose: chain slice out of bounds ({tr.pos}+{tr.chainLen} > {tr.islandLen})"
  if tr.chainLen > 0 && tr.candOrig != maxOrigInSlice tr.order tr.pos tr.chainLen then
    throw s!"island_compose: candOrig mismatch (expected {maxOrigInSlice tr.order tr.pos tr.chainLen}, got {tr.candOrig})"
  let expInv := computeHasInvertedTail tr.order tr.pos tr.chainLen
  if tr.claimedHasInvertedTail != expInv then
    throw s!"island_compose: invertedTail mismatch (expected {expInv}, got {tr.claimedHasInvertedTail})"
  let expMerged := expectedMergedDsDiscardMask expInv tr.evDsDiscardMask
  if tr.claimedMergedDsDiscardMask != expMerged then
    throw s!"island_compose: merged dsDiscard mismatch (expected {expMerged}, got {tr.claimedMergedDsDiscardMask})"
  if !checkLiveFlagsMatch expInv tr.baseLiveFlags tr.claimedLiveFlags then
    throw "island_compose: post-chain color live flags mismatch"
  pure ()

theorem validateIslandCompose_blocker_eq (tr : IslandComposeTrace)
    (h : validateIslandComposeWithReason tr = .ok ()) :
    tr.claimedBlockerOrd = expectedBlockerOrd tr.hasPrefixQuery tr.hasUmaBank tr.hasUmaRing := by
  unfold validateIslandComposeWithReason at h
  by_cases hc : tr.claimedBlockerOrd != expectedBlockerOrd tr.hasPrefixQuery tr.hasUmaBank tr.hasUmaRing
  · rw [ite_eq_left hc] at h; cases h
  · simpa only [bne_iff_ne, ne_eq, Decidable.not_not] using hc

private theorem islandCompose_pass_all (tr : IslandComposeTrace)
    (h : validateIslandComposeWithReason tr = .ok ()) :
    tr.claimedBlockerOrd = expectedBlockerOrd tr.hasPrefixQuery tr.hasUmaBank tr.hasUmaRing ∧
    tr.claimedDs = expectedCarriedMask tr.passOpen tr.openedPasses tr.hintsValid
      tr.explicitDs tr.hintDs tr.pendingDs ∧
    tr.claimedColor = expectedCarriedMask tr.passOpen tr.openedPasses tr.hintsValid
      tr.explicitColor tr.hintColor tr.pendingColor ∧
    tr.order.length = tr.islandLen ∧
    tr.pos + tr.chainLen ≤ tr.islandLen ∧
    (tr.chainLen > 0 → tr.candOrig = maxOrigInSlice tr.order tr.pos tr.chainLen) ∧
    tr.claimedHasInvertedTail = computeHasInvertedTail tr.order tr.pos tr.chainLen ∧
    tr.claimedMergedDsDiscardMask = expectedMergedDsDiscardMask
      (computeHasInvertedTail tr.order tr.pos tr.chainLen) tr.evDsDiscardMask ∧
    checkLiveFlagsMatch (computeHasInvertedTail tr.order tr.pos tr.chainLen)
      tr.baseLiveFlags tr.claimedLiveFlags = true := by
  unfold validateIslandComposeWithReason at h
  change (if tr.claimedBlockerOrd != expectedBlockerOrd tr.hasPrefixQuery tr.hasUmaBank tr.hasUmaRing
    then _ else
    if tr.claimedDs != expectedCarriedMask tr.passOpen tr.openedPasses tr.hintsValid
         tr.explicitDs tr.hintDs tr.pendingDs
    then _ else
    if tr.claimedColor != expectedCarriedMask tr.passOpen tr.openedPasses tr.hintsValid
         tr.explicitColor tr.hintColor tr.pendingColor
    then _ else
    if tr.order.length != tr.islandLen
    then _ else
    if tr.pos + tr.chainLen > tr.islandLen
    then _ else
    if tr.chainLen > 0 && tr.candOrig != maxOrigInSlice tr.order tr.pos tr.chainLen
    then _ else
    if tr.claimedHasInvertedTail != computeHasInvertedTail tr.order tr.pos tr.chainLen
    then _ else
    if tr.claimedMergedDsDiscardMask != expectedMergedDsDiscardMask
         (computeHasInvertedTail tr.order tr.pos tr.chainLen) tr.evDsDiscardMask
    then _ else
    if !checkLiveFlagsMatch (computeHasInvertedTail tr.order tr.pos tr.chainLen)
         tr.baseLiveFlags tr.claimedLiveFlags
    then _ else Except.ok ()) = Except.ok () at h
  by_cases h1 : tr.claimedBlockerOrd != expectedBlockerOrd tr.hasPrefixQuery tr.hasUmaBank tr.hasUmaRing
  · rw [ite_eq_left h1] at h; cases h
  rw [ite_eq_right h1] at h
  by_cases h2 : tr.claimedDs != expectedCarriedMask tr.passOpen tr.openedPasses tr.hintsValid
      tr.explicitDs tr.hintDs tr.pendingDs
  · rw [ite_eq_left h2] at h; cases h
  rw [ite_eq_right h2] at h
  by_cases h3 : tr.claimedColor != expectedCarriedMask tr.passOpen tr.openedPasses tr.hintsValid
      tr.explicitColor tr.hintColor tr.pendingColor
  · rw [ite_eq_left h3] at h; cases h
  rw [ite_eq_right h3] at h
  by_cases h4 : tr.order.length != tr.islandLen
  · rw [ite_eq_left h4] at h; cases h
  rw [ite_eq_right h4] at h
  by_cases h5 : tr.pos + tr.chainLen > tr.islandLen
  · rw [ite_eq_left h5] at h; cases h
  rw [ite_eq_right h5] at h
  by_cases h5b : (tr.chainLen > 0 && tr.candOrig != maxOrigInSlice tr.order tr.pos tr.chainLen) = true
  · rw [ite_eq_left h5b] at h; cases h
  rw [ite_eq_right h5b] at h
  by_cases h6 : tr.claimedHasInvertedTail != computeHasInvertedTail tr.order tr.pos tr.chainLen
  · rw [ite_eq_left h6] at h; cases h
  rw [ite_eq_right h6] at h
  by_cases h7 : tr.claimedMergedDsDiscardMask != expectedMergedDsDiscardMask
      (computeHasInvertedTail tr.order tr.pos tr.chainLen) tr.evDsDiscardMask
  · rw [ite_eq_left h7] at h; cases h
  rw [ite_eq_right h7] at h
  by_cases h8 : !checkLiveFlagsMatch (computeHasInvertedTail tr.order tr.pos tr.chainLen)
      tr.baseLiveFlags tr.claimedLiveFlags
  · rw [ite_eq_left h8] at h; cases h
  simp only [bne_iff_ne, ne_eq, Decidable.not_not, Nat.not_lt, Bool.not_eq_true',
             Bool.and_eq_true, decide_eq_true_eq, not_and] at h1 h2 h3 h4 h5 h5b h6 h7 h8
  refine ⟨h1, h2, h3, h4, h5, ?_, h6, h7, ?_⟩
  · intro hPos
    exact h5b hPos
  · cases hb : checkLiveFlagsMatch (computeHasInvertedTail tr.order tr.pos tr.chainLen) tr.baseLiveFlags tr.claimedLiveFlags <;> simp_all

theorem validateIslandCompose_carried_ds_eq (tr : IslandComposeTrace)
    (h : validateIslandComposeWithReason tr = .ok ()) :
    tr.claimedDs = expectedCarriedMask tr.passOpen tr.openedPasses tr.hintsValid
      tr.explicitDs tr.hintDs tr.pendingDs :=
  (islandCompose_pass_all tr h).2.1

theorem validateIslandCompose_carried_col_eq (tr : IslandComposeTrace)
    (h : validateIslandComposeWithReason tr = .ok ()) :
    tr.claimedColor = expectedCarriedMask tr.passOpen tr.openedPasses tr.hintsValid
      tr.explicitColor tr.hintColor tr.pendingColor :=
  (islandCompose_pass_all tr h).2.2.1

theorem validateIslandCompose_merged_ds_zero_on_inverted_tail (tr : IslandComposeTrace)
    (h : validateIslandComposeWithReason tr = .ok ())
    (hInv : tr.claimedHasInvertedTail = true) :
    tr.claimedMergedDsDiscardMask = 0 := by
  have ⟨_, _, _, _, _, _, hInvEq, hMergedEq, _⟩ := islandCompose_pass_all tr h
  have hExp : computeHasInvertedTail tr.order tr.pos tr.chainLen = true := by
    rw [← hInvEq, hInv]
  simp [expectedMergedDsDiscardMask, hExp] at hMergedEq
  exact hMergedEq

theorem validateIslandCompose_inverted_tail_forces_live (tr : IslandComposeTrace)
    (h : validateIslandComposeWithReason tr = .ok ())
    (hInv : tr.claimedHasInvertedTail = true)
    (b c : Bool) (hMem : (b, c) ∈ tr.baseLiveFlags.zip tr.claimedLiveFlags) :
    c = true := by
  have ⟨_, _, _, _, _, _, hInvEq, _, hLiveOk⟩ := islandCompose_pass_all tr h
  have hExp : computeHasInvertedTail tr.order tr.pos tr.chainLen = true := by
    rw [← hInvEq, hInv]
  simp only [checkLiveFlagsMatch, Bool.and_eq_true, List.all_eq_true] at hLiveOk
  have hPair := hLiveOk.2 (b, c) hMem
  simp [hExp] at hPair
  exact hPair

end Dxmt9TbdrValidator
