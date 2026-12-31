namespace Dxmt9Pass

/-!
# Tier 1b: Pass Store Elision & TBDR Barrier Soundness (R-VERIF-12.1..12.3)

Pure Lean 4 formalization of:
- `src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp` (`CbHazardTracker::subresourceMask`,
  3x3 `(consumerStage x producerStage)` monotonic barrier epoch matrix, RAW/WAR/WAW
  visibility classification);
- `src/dxmt9/metal/dxmt9_pass_store_elision.hpp` (abstract attachment memory
  refinement for `DontCare` load/store elision and dead-draw occlusion safety).
-/

def kAllSubresourcesMask : Nat := 18446744073709551615 -- 2^64 - 1

/-- Exact mirror of `CbHazardTracker::subresourceMask(mipLevel, slice)`. -/
def subresourceMask (mipLevel slice : Nat) : Nat :=
  if slice < 6 && mipLevel < 10 then
    1 <<< (slice * 10 + mipLevel)
  else if slice == 0 && mipLevel ≥ 10 && mipLevel < 14 then
    1 <<< (50 + mipLevel)
  else
    kAllSubresourcesMask

def subresourceBitIndex (mipLevel slice : Nat) : Option Nat :=
  if slice < 6 && mipLevel < 10 then
    some (slice * 10 + mipLevel)
  else if slice == 0 && mipLevel ≥ 10 && mipLevel < 14 then
    some (50 + mipLevel)
  else
    none

theorem subresourceBitIndex_lt_64 {mip slice idx : Nat}
    (h : subresourceBitIndex mip slice = some idx) : idx < 64 := by
  unfold subresourceBitIndex at h
  split at h
  · rename_i h1
    simp only [Bool.and_eq_true, decide_eq_true_eq] at h1
    injection h with heq; subst heq; omega
  · split at h
    · rename_i _ h2
      simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h2
      injection h with heq; subst heq; omega
    · cases h

/-- Distinct in-range `(mip, slice)` pairs map to strictly distinct bit indices in `0..63`. -/
theorem subresourceBitIndex_injective {m1 s1 m2 s2 i1 i2 : Nat}
    (h1 : subresourceBitIndex m1 s1 = some i1)
    (h2 : subresourceBitIndex m2 s2 = some i2)
    (hne : m1 ≠ m2 ∨ s1 ≠ s2) : i1 ≠ i2 := by
  unfold subresourceBitIndex at h1 h2
  split at h1 <;> split at h2
  · rename_i ha hb
    simp only [Bool.and_eq_true, decide_eq_true_eq] at ha hb
    injection h1 with e1; injection h2 with e2
    subst e1; subst e2; omega
  · split at h2
    · rename_i ha _ hb
      simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at ha hb
      injection h1 with e1; injection h2 with e2
      subst e1; subst e2; omega
    · cases h2
  · split at h1
    · rename_i _ ha hb
      simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at ha hb
      injection h1 with e1; injection h2 with e2
      subst e1; subst e2; omega
    · cases h1
  · split at h1
    · split at h2
      · simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at *
        injection h1 with e1; injection h2 with e2
        subst e1; subst e2; omega
      · cases h2
    · cases h1

/-- Out-of-range `(mip, slice)` fails closed to `kAllSubresourcesMask`. -/
theorem subresourceMask_fail_closed {mip slice : Nat}
    (h : subresourceBitIndex mip slice = none) :
    subresourceMask mip slice = kAllSubresourcesMask := by
  unfold subresourceBitIndex at h
  unfold subresourceMask
  split at h
  · cases h
  · rename_i h1
    have h1F : (decide (slice < 6) && decide (mip < 10)) = false := by
      cases hv : (decide (slice < 6) && decide (mip < 10)) <;> simp_all
    simp only [h1F, Bool.false_eq_true, ↓reduceIte]
    split at h
    · cases h
    · rename_i h2
      have h2F : (slice == 0 && decide (mip ≥ 10) && decide (mip < 14)) = false := by
        cases hv : (slice == 0 && decide (mip ≥ 10) && decide (mip < 14)) <;> simp_all
      simp only [h2F, Bool.false_eq_true, ↓reduceIte]

/-! ### 3x3 Monotonic Stage Barrier Matrix (`waited[consumer][producer]`) -/

def kNumStages : Nat := 3 -- 0=Blit, 1=Vertex, 2=Fragment

structure BarrierMatrix where
  waited : Nat → Nat → Nat := fun _ _ => 0

def recordBarrier (m : BarrierMatrix) (consumer producer epoch : Nat) : BarrierMatrix :=
  { waited := fun c p =>
      if c == consumer && p == producer then max (m.waited c p) epoch else m.waited c p }

def isSatisfied (m : BarrierMatrix) (consumer producer hazardEpoch : Nat) : Bool :=
  hazardEpoch ≤ m.waited consumer producer

/-- Recording a barrier on `(c, p1)` NEVER falsely satisfies an unrelated producer stage `p2 ≠ p1`. -/
theorem barrier_no_cross_producer_clobber (m : BarrierMatrix) (c p1 p2 epoch : Nat)
    (hne : p1 ≠ p2) :
    (recordBarrier m c p1 epoch).waited c p2 = m.waited c p2 := by
  unfold recordBarrier
  have hnef : (p2 == p1) = false := beq_false_of_ne (Ne.symm hne)
  simp [hnef]

theorem barrier_monotone (m : BarrierMatrix) (c p c0 p0 epoch : Nat) :
    m.waited c0 p0 ≤ (recordBarrier m c p epoch).waited c0 p0 := by
  unfold recordBarrier
  dsimp only
  split <;> omega

theorem barrier_satisfies_target (m : BarrierMatrix) (c p epoch : Nat) :
    isSatisfied (recordBarrier m c p epoch) c p epoch = true := by
  unfold isSatisfied recordBarrier
  simp only [beq_self_eq_true, Bool.and_self, ↓reduceIte, decide_eq_true_eq]
  omega

/-- Hazard classification: RAW and WAW require device visibility; WAR is execution-only. -/
inductive HazardKind where
  | raw
  | war
  | waw
  deriving Repr, DecidableEq, BEq

def needsDeviceVisibility : HazardKind → Bool
  | .raw => true
  | .waw => true
  | .war => false

theorem raw_waw_require_device_visibility (hk : HazardKind) :
    (hk = .raw ∨ hk = .waw) → needsDeviceVisibility hk = true := by
  intro h
  rcases h with rfl | rfl <;> rfl

/-! ### Pass Store & Load Elision Refinement (R-VERIF-12.1) -/

inductive LoadAction where
  | load
  | clear (val : Nat)
  | dontCare
  deriving Repr, DecidableEq, BEq

inductive StoreAction where
  | store
  | dontCare
  deriving Repr, DecidableEq, BEq

/-- One abstract pass over a single attachment:
- `loadAct`: how tile memory initializes from backing memory;
- `readsBeforeWrite`: whether any draw reads the tile before a full overwrite;
- `writeVal`: optional full overwrite produced by the pass;
- `storeAct`: whether tile memory writes back to backing memory. -/
structure AbstractPass where
  loadAct : LoadAction
  readsBeforeWrite : Bool
  writeVal : Option Nat
  storeAct : StoreAction
  deriving Repr, DecidableEq, BEq

def evalPass (mem : Nat) (p : AbstractPass) : Nat × Nat :=
  -- returns (observedReadVal, nextMem)
  let tile0 :=
    match p.loadAct with
    | .load => mem
    | .clear v => v
    | .dontCare => 0
  let observed := if p.readsBeforeWrite then tile0 else 0
  let tile1 :=
    match p.writeVal with
    | some v => v
    | none => tile0
  let nextMem :=
    match p.storeAct with
    | .store => tile1
    | .dontCare => mem
  (observed, nextMem)

/-- Replacing `LoadAction.load` with `LoadAction.dontCare` is sound iff the pass does NOT read
before writing AND unconditionally overwrites the attachment (`writeVal = some v`). -/
theorem dontCare_load_refines_load (mem v : Nat) (st : StoreAction) :
    evalPass mem { loadAct := .dontCare, readsBeforeWrite := false, writeVal := some v, storeAct := st } =
    evalPass mem { loadAct := .load, readsBeforeWrite := false, writeVal := some v, storeAct := st } := by
  simp [evalPass]

/-- Replacing `StoreAction.store` with `StoreAction.dontCare` on pass 1 is sound when pass 2
does not depend on `mem` (i.e. `loadAct` is `clear` or `dontCare` and overwrites on store). -/
theorem dontCare_store_refines_before_clear (mem : Nat) (p1 : AbstractPass) (cv : Nat)
    (p2 : AbstractPass) (hClear : p2.loadAct = .clear cv) (hStore : p2.storeAct = .store) :
    let (_, m1a) := evalPass mem { p1 with storeAct := .dontCare }
    let (_, m1b) := evalPass mem { p1 with storeAct := .store }
    evalPass m1a p2 = evalPass m1b p2 := by
  simp [evalPass, hClear, hStore]

/-! ### UMA Constant Ring Subpass Replay Gate & Monotonic Cursor Safety (R-VERIF-12.4) -/

inductive SubpassReplayGate where
  | allow
  | blockedQuery
  | blockedUmaNoRing
  deriving Repr, DecidableEq, BEq

/-- Exact mirror of `subpassReplayBlocker(island, hasUmaConstRing)` in
`src/dxmt9/metal/dxmt9_direct_metal_encoder.hpp`. -/
def evalSubpassReplayGate (hasQuery hasUma hasUmaRing : Bool) : SubpassReplayGate :=
  if hasQuery then .blockedQuery
  else if hasUma && !hasUmaRing then .blockedUmaNoRing
  else .allow

/-- Exact mirror of `!islandHasUma` pass-hoist guard on UMA-const islands. -/
def allowIslandHoist (hasUma : Bool) : Bool := !hasUma

theorem subpassReplayGate_query_always_blocks (hasUma hasUmaRing : Bool) :
    evalSubpassReplayGate true hasUma hasUmaRing = .blockedQuery := by
  rfl

theorem subpassReplayGate_uma_without_ring_blocks :
    evalSubpassReplayGate false true false = .blockedUmaNoRing := by
  rfl

theorem subpassReplayGate_uma_with_ring_allows_no_hoist :
    evalSubpassReplayGate false true true = .allow ∧ allowIslandHoist true = false := by
  exact ⟨rfl, rfl⟩

/-! ### Cohesive Island Policy Boundary (`hasUmaConst`, `hasSharedUp`, `hasInOrderUpload`) -/

/-- Whether an island requires a live shared UMA ring binding for scratch replay. -/
def islandRequiresUmaRing (hasUmaConst hasSharedUp : Bool) : Bool :=
  hasUmaConst || hasSharedUp

/-- Whether an island must stay strictly in producer order (shadow-pass hoisting disabled). -/
def islandNeedsInOrder (hasUmaConst hasSharedUp hasInOrderUpload : Bool) : Bool :=
  hasUmaConst || hasSharedUp || hasInOrderUpload

/-- Extended hoist gate covering UMA constant banks, shared `UMA_UP` snapshots, and
in-order pure buffer uploads. -/
def allowIslandHoistEx (hasUmaConst hasSharedUp hasInOrderUpload : Bool) : Bool :=
  !(islandNeedsInOrder hasUmaConst hasSharedUp hasInOrderUpload)

/-- Extended island replay gate requiring a live UMA ring whenever either `UMA_CONST_BANK`
or `UMA_UP` appears in the island. -/
def evalSubpassReplayGateEx (hasQuery hasUmaConst hasSharedUp hasUmaRing : Bool) :
    SubpassReplayGate :=
  evalSubpassReplayGate hasQuery (islandRequiresUmaRing hasUmaConst hasSharedUp) hasUmaRing

/-- Pair-admission diagnostic bucket ordinal matching `SubpassFusionDiagReason`:
`0 = PairBlockedChunk`, `1 = PairBlockedQuery`, `2 = PairBlockedSharedUp`,
`3 = PairBlockedSegment`, `4 = PairBlockedUpload`, `5 = PairReady`. -/
def evalSubpassPairGateOrd
    (scanChunk splitByPerN hitQueryOrInPassClear hasSharedUp hasUmaRing
     boundedContiguous hasBlockingUpload : Bool) : Nat :=
  if !scanChunk || splitByPerN then 0
  else if hitQueryOrInPassClear then 1
  else if hasSharedUp && !hasUmaRing then 2
  else if !boundedContiguous then 3
  else if hasBlockingUpload then 4
  else 5

theorem allowIslandHoistEx_uma_eq (hasUma : Bool) :
    allowIslandHoistEx hasUma false false = allowIslandHoist hasUma := by
  cases hasUma <;> rfl

theorem allowIslandHoistEx_sharedUp_false (hasUma hasUp : Bool) :
    allowIslandHoistEx hasUma true hasUp = false := by
  cases hasUma <;> cases hasUp <;> rfl

theorem allowIslandHoistEx_upload_false (hasUma hasShared : Bool) :
    allowIslandHoistEx hasUma hasShared true = false := by
  cases hasUma <;> cases hasShared <;> rfl

theorem evalSubpassReplayGateEx_sharedUp_without_ring_blocks (hasUma : Bool) :
    evalSubpassReplayGateEx false hasUma true false = .blockedUmaNoRing := by
  cases hasUma <;> rfl

theorem evalSubpassReplayGateEx_sharedUp_with_ring_allows_no_hoist (hasUma hasUp : Bool) :
    evalSubpassReplayGateEx false hasUma true true = .allow ∧
    allowIslandHoistEx hasUma true hasUp = false := by
  cases hasUma <;> cases hasUp <;> exact ⟨rfl, rfl⟩

theorem evalSubpassPairGateOrd_sharedUp_requires_ring
    (hasBlockingUpload : Bool) :
    evalSubpassPairGateOrd true false false true false true hasBlockingUpload = 2 := by
  cases hasBlockingUpload <;> rfl

theorem evalSubpassPairGateOrd_sharedUp_with_ring_ready :
    evalSubpassPairGateOrd true false false true true true false = 5 := by
  rfl

/-! ### In-Order Lazy Replay Window & Static Pair Pre-Filter Policy -/

/-- Close any preexisting open pass before entering an island only when pass hoisting is active;
in-order islands execute unfused passes directly on the live state without splitting. -/
def shouldClosePassBeforeIsland (useHoist : Bool) : Bool := useHoist

/-- Restore logical state snapshots before unfused island passes only when pass hoisting is active;
in-order islands stream unfused passes directly in producer order. -/
def shouldCopyStateBeforeUnfusedPass (useHoist : Bool) : Bool := useHoist

/-- O(1) static pair pre-filter ordinal before entering dry-run/scratch replay:
`0 = NotFeeding`, `1 = RejectSrgb`, `2 = RejectProdOpenAtEnd`, `3 = RejectDsMismatch`,
`4 = RejectSurfaceIncompatible`, `5 = RejectPsCoord`, `6 = RejectVsNotPassthrough`,
`7 = EligibleForDryRun`. -/
def evalFusionPairPreFilterOrd
    (feedsRt prodOpenAtEnd anySrgb dsConflict surfacesCompatible : Bool)
    (consumerShaderPreRejectOrd : Nat) : Nat :=
  if !feedsRt then 0
  else if anySrgb then 1
  else if prodOpenAtEnd then 2
  else if dsConflict then 3
  else if !surfacesCompatible then 4
  else if consumerShaderPreRejectOrd == 1 then 5
  else if consumerShaderPreRejectOrd == 2 then 6
  else 7

theorem inOrder_island_skips_preClose_and_unfusedCopy :
    shouldClosePassBeforeIsland false = false ∧
    shouldCopyStateBeforeUnfusedPass false = false := by
  exact ⟨rfl, rfl⟩

theorem evalFusionPairPreFilterOrd_requires_all_static_checks
    (feedsRt prodOpenAtEnd anySrgb dsConflict surfacesCompatible : Bool)
    (consumerShaderPreRejectOrd : Nat)
    (h : evalFusionPairPreFilterOrd feedsRt prodOpenAtEnd anySrgb dsConflict
           surfacesCompatible consumerShaderPreRejectOrd = 7) :
    feedsRt = true ∧ prodOpenAtEnd = false ∧ anySrgb = false ∧
    dsConflict = false ∧ surfacesCompatible = true ∧
    consumerShaderPreRejectOrd ≠ 1 ∧ consumerShaderPreRejectOrd ≠ 2 := by
  unfold evalFusionPairPreFilterOrd at h
  cases feedsRt <;> simp at h
  cases anySrgb <;> simp at h
  cases prodOpenAtEnd <;> simp at h
  cases dsConflict <;> simp at h
  cases surfacesCompatible <;> simp at h
  by_cases h1 : consumerShaderPreRejectOrd = 1
  · simp [h1] at h
  by_cases h2 : consumerShaderPreRejectOrd = 2
  · simp [h2] at h
  exact ⟨rfl, rfl, rfl, rfl, rfl, h1, h2⟩

/-- Per-slot O(1) fusion consumer pre-reject ordinal:
`0 = Allow/Unknown (fail-open)`, `1 = RejectPsCoord`, `2 = RejectVsNotPassthrough`. -/
def evalConsumerSlotPreRejectOrd
    (isVertexSlot isProgrammablePs psKnown psSlotValid psSlotVPos vsKnown vsValid : Bool) : Nat :=
  if isVertexSlot then
    if vsKnown then 2 else 0
  else if !isProgrammablePs || !psKnown then 0
  else if !psSlotValid then 1
  else if !psSlotVPos && vsKnown && !vsValid then 2
  else 0

/-- Combine whole-pass and producer-fed per-slot consumer pre-reject ordinals.
`RejectPsCoord` (`1`) strictly takes precedence over `RejectVsNotPassthrough` (`2`). -/
def combineConsumerPreRejectOrd
    (passWholePreReject : Nat) (fedRejectPsCoord fedRejectVs : Bool) : Nat :=
  if passWholePreReject == 1 || fedRejectPsCoord then 1
  else if passWholePreReject == 2 || fedRejectVs then 2
  else 0

theorem evalConsumerSlotPreRejectOrd_failOpen_unknown :
    (∀ isProg psKnown psVal psVPos vsVal,
      evalConsumerSlotPreRejectOrd true isProg psKnown psVal psVPos false vsVal = 0) ∧
    (∀ isProg psVal psVPos vsKnown vsVal,
      evalConsumerSlotPreRejectOrd false isProg false psVal psVPos vsKnown vsVal = 0) ∧
    (∀ psKnown psVal psVPos vsKnown vsVal,
      evalConsumerSlotPreRejectOrd false false psKnown psVal psVPos vsKnown vsVal = 0) ∧
    (∀ vsKnown vsVal,
      evalConsumerSlotPreRejectOrd false true true true true vsKnown vsVal = 0) := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · intro isProg psKnown psVal psVPos vsVal; rfl
  · intro isProg psVal psVPos vsKnown vsVal
    cases isProg <;> rfl
  · intro psKnown psVal psVPos vsKnown vsVal; rfl
  · intro vsKnown vsVal; rfl

theorem evalConsumerSlotPreRejectOrd_rejects_invalid_ps_slot
    (psSlotVPos vsKnown vsValid : Bool) :
    evalConsumerSlotPreRejectOrd false true true false psSlotVPos vsKnown vsValid = 1 := by
  rfl

theorem combineConsumerPreRejectOrd_ps_takes_precedence (w : Nat) (v : Bool) :
    combineConsumerPreRejectOrd w true v = 1 := by
  unfold combineConsumerPreRejectOrd
  simp

theorem combineConsumerPreRejectOrd_allow_iff (w : Nat) (p v : Bool)
    (h : combineConsumerPreRejectOrd w p v = 0) :
    w ≠ 1 ∧ w ≠ 2 ∧ p = false ∧ v = false := by
  unfold combineConsumerPreRejectOrd at h
  cases p <;> cases v <;> simp at h
  · by_cases hw1 : w = 1
    · simp [hw1] at h
    · by_cases hw2 : w = 2
      · simp [hw2] at h
      · exact ⟨hw1, hw2, rfl, rfl⟩
  · by_cases hw1 : w = 1 <;> simp [hw1] at h

/-! ### In-Order Pure Buffer Upload Bridging & Non-Mutating Range Overlay Lookup -/

/-- Only buffer-only `UploadCommit` records (zero texture uploads) may stay inside an
in-order subpass island without closing the Metal render pass. -/
def isPureBufferUpload (hasTextureUpload : Bool) : Bool := !hasTextureUpload

/-- Allow an inter-pass gap to be bridged inside an in-order island only when the preceding
pass feeds the next pass and the gap contains strictly state/constant or pure-buffer uploads. -/
def canBridgeUploadGapInOrder (prevFeedsCur gapOnlyStateOrPureBufUpload : Bool) : Bool :=
  prevFeedsCur && gapOnlyStateOrPureBufUpload

/-- Non-mutating reverse-order geometry-proof range lookup outcome against a pending upload:
`0 = HitSlice`, `1 = FailClosed`, `2 = ClampAndContinue`, `3 = DisjointContinue`. -/
def evalPendingUploadRangeLookup
    (byteOffset copyDst copySize : Nat) (isDiscardFull : Bool) : Nat :=
  if copySize > 0 && byteOffset >= copyDst && byteOffset - copyDst < copySize then 0
  else if isDiscardFull then 1
  else if copySize > 0 && byteOffset < copyDst then 2
  else 3

theorem isPureBufferUpload_rejects_texture :
    isPureBufferUpload true = false := by
  rfl

theorem canBridgeUploadGapInOrder_requires_feed_and_pure_gap
    (prevFeedsCur gapSafe : Bool)
    (h : canBridgeUploadGapInOrder prevFeedsCur gapSafe = true) :
    prevFeedsCur = true ∧ gapSafe = true := by
  unfold canBridgeUploadGapInOrder at h
  cases prevFeedsCur <;> cases gapSafe <;> simp_all

theorem pendingUploadLookup_discard_never_falls_through
    (off dst sz : Nat) :
    evalPendingUploadRangeLookup off dst sz true ≠ 2 ∧
    evalPendingUploadRangeLookup off dst sz true ≠ 3 := by
  unfold evalPendingUploadRangeLookup
  split <;> simp

theorem pendingUploadLookup_prefix_clamps
    (off dst sz : Nat) (hSz : sz > 0) (hLt : off < dst) :
    evalPendingUploadRangeLookup off dst sz false = 2 := by
  unfold evalPendingUploadRangeLookup
  have hNotGe : ¬(off ≥ dst) := Nat.not_le_of_gt hLt
  simp [hSz, hLt, hNotGe]

theorem pendingUploadLookup_hit_in_range
    (off dst sz : Nat) (d : Bool) (hSz : sz > 0)
    (hGe : dst ≤ off) (hLt : off < dst + sz) :
    evalPendingUploadRangeLookup off dst sz d = 0 := by
  unfold evalPendingUploadRangeLookup
  have hSub : off - dst < sz := by omega
  simp [hSz, hGe, hSub]

/-! ### Vertex Shader Position Transform Kind Classification -/

/-- Pure classification of `VsPosTransformKind` ordinals:
`0=None, 1=DirectNdc, 2=ColMajorMat4, 3=RowMajorMat4, 4=DirectNdcW1, 5=RowMajorMat4W1`. -/
def vsPosTransformIsValid (kind : Nat) : Bool := kind >= 1 && kind <= 5

def vsPosTransformIsDirectNdc (kind : Nat) : Bool := kind == 1 || kind == 4

def vsPosTransformIsMatrix (kind : Nat) : Bool := kind == 2 || kind == 3 || kind == 5

def vsPosTransformForcesWOne (kind : Nat) : Bool := kind == 4 || kind == 5

theorem vsPosTransform_partition (k : Nat) (h : vsPosTransformIsValid k = true) :
    (vsPosTransformIsDirectNdc k != vsPosTransformIsMatrix k) = true := by
  unfold vsPosTransformIsValid at h
  unfold vsPosTransformIsDirectNdc vsPosTransformIsMatrix
  have hbounds : 1 ≤ k ∧ k ≤ 5 := by
    simp [Bool.and_eq_true, decide_eq_true_eq] at h
    exact h
  have : k = 1 ∨ k = 2 ∨ k = 3 ∨ k = 4 ∨ k = 5 := by omega
  rcases this with rfl | rfl | rfl | rfl | rfl <;> decide

theorem vsPosTransform_forcesWOne_implies_valid (k : Nat)
    (h : vsPosTransformForcesWOne k = true) : vsPosTransformIsValid k = true := by
  unfold vsPosTransformForcesWOne at h
  unfold vsPosTransformIsValid
  have : k = 4 ∨ k = 5 := by
    simp [Bool.or_eq_true, beq_iff_eq] at h
    exact h
  rcases this with rfl | rfl <;> decide

/-- Non-decreasing list of UMA ring cursors across passes in original chunk order. -/
def nonDecreasing : List Nat → Prop
  | [] => True
  | [_] => True
  | a :: b :: rest => a ≤ b ∧ nonDecreasing (b :: rest)

theorem nonDecreasing_head_le_all {a : Nat} {xs : List Nat}
    (h : nonDecreasing (a :: xs)) : ∀ x ∈ xs, a ≤ x := by
  induction xs generalizing a with
  | nil => intro x hx; cases hx
  | cons b rest ih =>
    rcases h with ⟨hab, hrest⟩
    intro x hx
    cases hx with
    | head => exact hab
    | tail _ hmem => exact Nat.le_trans hab (ih hrest x hmem)

/-- Under in-order execution (`allowIslandHoist true = false`), for ANY mid-chunk CB split
`xs = prefix ++ suffix` of a non-decreasing UMA cursor list, every cursor in `prefix` is
`≤` every cursor in `suffix`. Hence retiring `prefix`'s high-water cursor on CB #1
completion can NEVER overtake or release any UMA slice still read by CB #2 (`suffix`). -/
theorem inOrder_split_preserves_cursor_order (pref suff : List Nat)
    (hMono : nonDecreasing (pref ++ suff)) :
    ∀ p ∈ pref, ∀ s ∈ suff, p ≤ s := by
  induction pref with
  | nil => intro p hp; cases hp
  | cons a rest ih =>
    intro p hp s hs
    cases hp with
    | head =>
      have hall := nonDecreasing_head_le_all hMono
      exact hall s (List.mem_append_right rest hs)
    | tail _ hmem =>
      have htail : nonDecreasing (rest ++ suff) := by
        cases hEq : rest ++ suff with
        | nil => trivial
        | cons b tl =>
          rw [List.cons_append, hEq] at hMono
          exact hMono.2
      exact ih htail p hmem s hs

/-! ### Fullscreen Opaque Overwrite No-Op Render-State Predicates (R-VERIF-12.5) -/

/-- D3D9 comparison function code `8` = `D3DCMP_ALWAYS`. -/
def d3dCmpAlways : Nat := 8

/-- D3D9 blend factor / op codes (`D3DBLEND_ZERO = 1`, `D3DBLEND_ONE = 2`, `D3DBLENDOP_ADD = 1`). -/
def d3dBlendZero : Nat := 1
def d3dBlendOne : Nat := 2
def d3dBlendOpAdd : Nat := 1

/-- Exact mirror of `alphaTestIsAlwaysPass` in `src/dxmt9/metal/dxmt9_tbdr_subpass_fusion.hpp`. -/
def alphaTestIsAlwaysPass (alphaEnable alphaFunc : Nat) : Bool :=
  alphaEnable == 0 || alphaFunc == d3dCmpAlways

/-- Exact mirror of `stencilTestIsAlwaysPass` in `src/dxmt9/metal/dxmt9_tbdr_subpass_fusion.hpp`. -/
def stencilTestIsAlwaysPass (stencilEnable stencilFunc twoSidedEnable ccwFunc : Nat) : Bool :=
  stencilEnable == 0 ||
    (stencilFunc == d3dCmpAlways && (twoSidedEnable == 0 || ccwFunc == d3dCmpAlways))

/-- Exact mirror of `blendIsOpaqueOverwrite` in `src/dxmt9/metal/dxmt9_tbdr_subpass_fusion.hpp`. -/
def blendIsOpaqueOverwrite (blendEnable srcRgb dstRgb opRgb sepAlpha srcA dstA opA : Nat) : Bool :=
  blendEnable == 0 ||
    (srcRgb == d3dBlendOne && dstRgb == d3dBlendZero && opRgb == d3dBlendOpAdd &&
      (sepAlpha == 0 || (srcA == d3dBlendOne && dstA == d3dBlendZero && opA == d3dBlendOpAdd)))

/-- Abstract D3D9 comparison evaluation: `D3DCMP_ALWAYS` (`8`) passes unconditionally. -/
def evalD3dCmp (func : Nat) (lhs rhs : Nat) : Bool :=
  match func with
  | 1 => false            -- NEVER
  | 2 => lhs < rhs        -- LESS
  | 3 => lhs == rhs       -- EQUAL
  | 4 => lhs ≤ rhs        -- LESSEQUAL
  | 5 => lhs > rhs        -- GREATER
  | 6 => lhs != rhs       -- NOTEQUAL
  | 7 => lhs ≥ rhs        -- GREATEREQUAL
  | 8 => true             -- ALWAYS
  | _ => false

/-- Abstract D3D9 blend channel evaluation (`ONE * src + ZERO * dst = src`). -/
def evalBlendChannel (enable srcFac dstFac op srcVal dstVal : Nat) : Nat :=
  if enable == 0 then srcVal
  else if srcFac == d3dBlendOne && dstFac == d3dBlendZero && op == d3dBlendOpAdd then srcVal
  else srcVal + dstVal

theorem alphaTestIsAlwaysPass_sound (enable func fragA refA : Nat)
    (h : alphaTestIsAlwaysPass enable func = true) :
    (enable == 0 || evalD3dCmp func fragA refA) = true := by
  unfold alphaTestIsAlwaysPass at h
  cases hEn : (enable == 0) with
  | true => simp
  | false =>
    simp [hEn] at h
    simp [h, d3dCmpAlways, evalD3dCmp]

theorem stencilTestIsAlwaysPass_sound (enable frontFunc twoSided ccwFunc isBack refS bufS : Nat)
    (h : stencilTestIsAlwaysPass enable frontFunc twoSided ccwFunc = true) :
    let effFunc := if twoSided != 0 && isBack != 0 then ccwFunc else frontFunc
    (enable == 0 || evalD3dCmp effFunc refS bufS) = true := by
  unfold stencilTestIsAlwaysPass at h
  cases hEn : (enable == 0) with
  | true => simp
  | false =>
    simp [hEn] at h
    rcases h with ⟨hFront, hBack⟩
    dsimp only
    cases twoSided with
    | zero =>
      simp [hFront, d3dCmpAlways, evalD3dCmp]
    | succ k =>
      have hCcw : ccwFunc = d3dCmpAlways := by
        simpa using hBack
      cases isBack with
      | zero => simp [hFront, d3dCmpAlways, evalD3dCmp]
      | succ m => simp [hCcw, d3dCmpAlways, evalD3dCmp]

theorem blendIsOpaqueOverwrite_sound
    (enable srcRgb dstRgb opRgb sepA srcA dstA opA sRgb dRgb sA dA : Nat)
    (h : blendIsOpaqueOverwrite enable srcRgb dstRgb opRgb sepA srcA dstA opA = true) :
    evalBlendChannel enable srcRgb dstRgb opRgb sRgb dRgb = sRgb ∧
    evalBlendChannel enable (if sepA != 0 then srcA else srcRgb)
      (if sepA != 0 then dstA else dstRgb) (if sepA != 0 then opA else opRgb) sA dA = sA := by
  unfold blendIsOpaqueOverwrite at h
  cases hEn : (enable == 0) with
  | true =>
    simp [evalBlendChannel, hEn]
  | false =>
    simp [hEn] at h
    rcases h with ⟨⟨⟨hSr, hDr⟩, hOr⟩, hSep⟩
    constructor
    · simp [evalBlendChannel, hEn, hSr, hDr, hOr]
    · cases sepA with
      | zero =>
        simp [evalBlendChannel, hEn, hSr, hDr, hOr]
      | succ k =>
        have hAlpha : srcA = d3dBlendOne ∧ dstA = d3dBlendZero ∧ opA = d3dBlendOpAdd := by
          simpa [and_assoc] using hSep
        rcases hAlpha with ⟨hSa, hDa, hOa⟩
        simp [evalBlendChannel, hEn, hSa, hDa, hOa]

theorem dontCare_store_refines_before_fullscreen_overwrite (mem v2 : Nat) (p1 : AbstractPass) :
    let p2 : AbstractPass :=
      { loadAct := .dontCare, readsBeforeWrite := false, writeVal := some v2, storeAct := .store }
    let (_, m1a) := evalPass mem { p1 with storeAct := .dontCare }
    let (_, m1b) := evalPass mem { p1 with storeAct := .store }
    evalPass m1a p2 = evalPass m1b p2 := by
  simp [evalPass]

/-- Scalar barrier satisfaction predicate extracted to `dxmt9_tbdr_pass_tables.generated.hpp`. -/
def isSatisfiedScalar (waited hazardEpoch : Nat) : Bool :=
  hazardEpoch <= waited

theorem isSatisfiedScalar_eq (m : BarrierMatrix) (c p hazardEpoch : Nat) :
    isSatisfiedScalar (m.waited c p) hazardEpoch = isSatisfied m c p hazardEpoch := rfl

/-! ### F-BACK-46.12: Untrusted Scheduler + Certified Safety Boundary -/

/-- Island scheduling admission kernel extending `allowIslandHoistEx`.
Islands with in-order pure-buffer uploads remain strictly in order.
Islands referencing UMA constant banks or shared `UMA_UP` slices may be reordered
ONLY when a live UMA ring is bound AND the island commits atomically in a single
command buffer (`atomicSingleCb = true`, i.e. `midChunkPolicy == Off`). -/
def allowIslandSchedule
    (hasUmaConst hasSharedUp hasInOrderUpload hasUmaRing atomicSingleCb : Bool) : Bool :=
  if allowIslandHoistEx hasUmaConst hasSharedUp hasInOrderUpload then
    true
  else if hasInOrderUpload then
    false
  else
    hasUmaRing && atomicSingleCb

theorem allowIslandSchedule_inOrderUpload_false
    (hasUmaConst hasSharedUp hasUmaRing atomicSingleCb : Bool) :
    allowIslandSchedule hasUmaConst hasSharedUp true hasUmaRing atomicSingleCb = false := by
  unfold allowIslandSchedule allowIslandHoistEx islandNeedsInOrder
  cases hasUmaConst <;> cases hasSharedUp <;> rfl

theorem allowIslandSchedule_nonAtomic_eq_hoistEx
    (hasUmaConst hasSharedUp hasInOrderUpload hasUmaRing : Bool) :
    allowIslandSchedule hasUmaConst hasSharedUp hasInOrderUpload hasUmaRing false =
      allowIslandHoistEx hasUmaConst hasSharedUp hasInOrderUpload := by
  unfold allowIslandSchedule
  cases allowIslandHoistEx hasUmaConst hasSharedUp hasInOrderUpload <;>
    cases hasInOrderUpload <;> simp

theorem allowIslandSchedule_uma_requires_ring_and_atomic
    (hasUmaConst hasSharedUp hasInOrderUpload hasUmaRing atomicSingleCb : Bool)
    (hUma : hasUmaConst = true ∨ hasSharedUp = true)
    (hOk : allowIslandSchedule hasUmaConst hasSharedUp hasInOrderUpload hasUmaRing atomicSingleCb = true) :
    hasUmaRing = true ∧ atomicSingleCb = true ∧ hasInOrderUpload = false := by
  have hHoist : allowIslandHoistEx hasUmaConst hasSharedUp hasInOrderUpload = false := by
    unfold allowIslandHoistEx islandNeedsInOrder
    rcases hUma with rfl | rfl <;> simp
  unfold allowIslandSchedule at hOk
  rw [hHoist] at hOk
  cases hasInOrderUpload
  · simp only [Bool.false_eq_true, ↓reduceIte, Bool.and_eq_true] at hOk
    exact ⟨hOk.1, hOk.2, rfl⟩
  · simp at hOk

def listMax : List Nat → Nat
  | [] => 0
  | x :: xs => max x (listMax xs)

theorem mem_le_listMax {x : Nat} {xs : List Nat} (hMem : x ∈ xs) : x ≤ listMax xs := by
  induction xs with
  | nil => cases hMem
  | cons y ys ih =>
    unfold listMax
    cases hMem with
    | head => exact Nat.le_max_left x (listMax ys)
    | tail _ hTail => exact Nat.le_trans (ih hTail) (Nat.le_max_right y (listMax ys))

/-- Under atomic single-CB commit, retiring `listMax orig` after the entire
reordered island completes can never overtake any cursor read by any pass in
any permutation `reordered` of `orig`. -/
theorem atomic_single_cb_permutation_preserves_cursor_liveness
    (orig reordered : List Nat)
    (hSubset : ∀ c, c ∈ reordered → c ∈ orig) :
    ∀ c ∈ reordered, c ≤ listMax orig := by
  intro c hc
  exact mem_le_listMax (hSubset c hc)

/-- Adjacent scheduled-pass coalescing decision kernel.
Two consecutive events in a certified schedule may share one physical
`MTL4RenderCommandEncoder` iff both are valid non-opaque passes, share exact
`(RT[0..3], DS)` and `srgbWriteEnable`, preserve original order (`prevOrig < curOrig`),
have no clear on the incoming pass, have no active-pass self-RAW feedback hazard,
and neither crosses a fusion producer-consumer edge. -/
def canCoalesceScheduledPair
    (prevValid curValid sameTargets sameSrgb origOrderIncreasing
     curHasClear hasSelfRawHazard curFeedsNextFusion : Bool) : Bool :=
  prevValid && curValid && sameTargets && sameSrgb && origOrderIncreasing &&
  !curHasClear && !hasSelfRawHazard && !curFeedsNextFusion

theorem canCoalesceScheduledPair_rejects_clear
    (prevValid curValid sameTargets sameSrgb origOrderIncreasing
     hasSelfRawHazard curFeedsNextFusion : Bool) :
    canCoalesceScheduledPair prevValid curValid sameTargets sameSrgb origOrderIncreasing
      true hasSelfRawHazard curFeedsNextFusion = false := by
  simp [canCoalesceScheduledPair]

theorem canCoalesceScheduledPair_rejects_raw_hazard
    (prevValid curValid sameTargets sameSrgb origOrderIncreasing
     curHasClear curFeedsNextFusion : Bool) :
    canCoalesceScheduledPair prevValid curValid sameTargets sameSrgb origOrderIncreasing
      curHasClear true curFeedsNextFusion = false := by
  simp [canCoalesceScheduledPair]

theorem canCoalesceScheduledPair_rejects_fusion_boundary
    (prevValid curValid sameTargets sameSrgb origOrderIncreasing
     curHasClear hasSelfRawHazard : Bool) :
    canCoalesceScheduledPair prevValid curValid sameTargets sameSrgb origOrderIncreasing
      curHasClear hasSelfRawHazard true = false := by
  simp [canCoalesceScheduledPair]

theorem canCoalesceScheduledPair_sound_preconditions
    (prevValid curValid sameTargets sameSrgb origOrderIncreasing
     curHasClear hasSelfRawHazard curFeedsNextFusion : Bool)
    (h : canCoalesceScheduledPair prevValid curValid sameTargets sameSrgb origOrderIncreasing
           curHasClear hasSelfRawHazard curFeedsNextFusion = true) :
    prevValid = true ∧ curValid = true ∧ sameTargets = true ∧ sameSrgb = true ∧
    origOrderIncreasing = true ∧ curHasClear = false ∧ hasSelfRawHazard = false ∧
    curFeedsNextFusion = false := by
  simp only [canCoalesceScheduledPair, Bool.and_eq_true, Bool.not_eq_true'] at h
  exact ⟨h.1.1.1.1.1.1.1, h.1.1.1.1.1.1.2, h.1.1.1.1.1.2, h.1.1.1.1.2,
         h.1.1.1.2, h.1.1.2, h.1.2, h.2⟩

/-- Final store/defer/chunk-end hint tuple for a coalesced physical pass group. -/
structure GroupStoreHints where
  colorDiscardMask : Nat
  dsDiscardMask : Nat
  deferColorStoreMask : Nat
  deferDsStore : Bool
  openAtChunkEnd : Bool
  deriving Repr, DecidableEq, BEq

/-- Inherit store/defer/openAtChunkEnd hints strictly from the group's tail member,
and force all five conservatively to `0`/`false` whenever the group is invalid or
an earlier original pass appears after the group (`hasInvertedTail = true`). -/
def finalizeGroupStoreHints
    (groupValid hasInvertedTail : Bool)
    (tailColorDiscard tailDsDiscard tailDeferColor : Nat)
    (tailDeferDs tailOpenAtEnd : Bool) : GroupStoreHints :=
  if groupValid && !hasInvertedTail then
    { colorDiscardMask := tailColorDiscard &&& 0xf
    , dsDiscardMask := tailDsDiscard &&& 0x6
    , deferColorStoreMask := tailDeferColor &&& 0xf
    , deferDsStore := tailDeferDs
    , openAtChunkEnd := tailOpenAtEnd }
  else
    { colorDiscardMask := 0
    , dsDiscardMask := 0
    , deferColorStoreMask := 0
    , deferDsStore := false
    , openAtChunkEnd := false }

theorem finalizeGroupStoreHints_inverted_tail_zero
    (groupValid : Bool) (tcd tdd tdfc : Nat) (tdfd topen : Bool) :
    finalizeGroupStoreHints groupValid true tcd tdd tdfc tdfd topen =
      ⟨0, 0, 0, false, false⟩ := by
  simp [finalizeGroupStoreHints]

theorem finalizeGroupStoreHints_invalid_zero
    (hasInvertedTail : Bool) (tcd tdd tdfc : Nat) (tdfd topen : Bool) :
    finalizeGroupStoreHints false hasInvertedTail tcd tdd tdfc tdfd topen =
      ⟨0, 0, 0, false, false⟩ := by
  simp [finalizeGroupStoreHints]

theorem finalizeGroupStoreHints_bounds
    (groupValid hasInvertedTail : Bool) (tcd tdd tdfc : Nat) (tdfd topen : Bool) :
    let h := finalizeGroupStoreHints groupValid hasInvertedTail tcd tdd tdfc tdfd topen
    h.colorDiscardMask ≤ 0xf ∧ h.dsDiscardMask ≤ 0x6 ∧ h.deferColorStoreMask ≤ 0xf := by
  unfold finalizeGroupStoreHints
  split
  · exact ⟨Nat.and_le_right, Nat.and_le_right, Nat.and_le_right⟩
  · decide

/-- Serial execution of two consecutive passes sharing one attachment. -/
def evalTwoSerial (mem : Nat) (p1 p2 : AbstractPass) : (Nat × Nat) × Nat :=
  let (obs1, mem1) := evalPass mem p1
  let (obs2, mem2) := evalPass mem1 p2
  ((obs1, obs2), mem2)

/-- Coalesced execution of two passes inside a single physical TBDR render pass:
load once via `p1.loadAct`, run `p1` then `p2` on tile memory, store once via `groupStore`. -/
def evalCoalescedPhysical (mem : Nat) (p1 p2 : AbstractPass) (groupStore : StoreAction) :
    (Nat × Nat) × Nat :=
  let tile0 :=
    match p1.loadAct with
    | .load => mem
    | .clear v => v
    | .dontCare => 0
  let obs1 := if p1.readsBeforeWrite then tile0 else 0
  let tile1 :=
    match p1.writeVal with
    | some v => v
    | none => tile0
  let obs2 := if p2.readsBeforeWrite then tile1 else 0
  let tile2 :=
    match p2.writeVal with
    | some v => v
    | none => tile1
  let nextMem :=
    match groupStore with
    | .store => tile2
    | .dontCare => mem
  ((obs1, obs2), nextMem)

/-- Coalescing two passes with `p1.storeAct = .store`, `p2.loadAct = .load`, and
`p2.storeAct = .store` refines serial execution for every initial memory state. -/
theorem coalesced_physical_pass_refines_serial (mem : Nat) (p1 p2 : AbstractPass)
    (hStore1 : p1.storeAct = .store) (hLoad2 : p2.loadAct = .load)
    (hStore2 : p2.storeAct = .store) :
    evalCoalescedPhysical mem p1 p2 p2.storeAct = evalTwoSerial mem p1 p2 := by
  simp [evalCoalescedPhysical, evalTwoSerial, evalPass, hStore1, hLoad2, hStore2]

/-- Negative control: adopting `p1.storeAct = .dontCare` for a coalesced group
whose tail `p2` writes `v2 ≠ mem` and stores loses `p2`'s write. -/
theorem buggy_coalesced_using_head_dontCare_refuted :
    let p1 : AbstractPass := { loadAct := .load, readsBeforeWrite := false, writeVal := some 1, storeAct := .dontCare }
    let p2 : AbstractPass := { loadAct := .load, readsBeforeWrite := false, writeVal := some 2, storeAct := .store }
    evalCoalescedPhysical 0 p1 p2 p1.storeAct ≠ evalTwoSerial 0 p1 p2 := by
  decide

theorem composeGroupUnionMask_covers_both (a b i : Nat)
    (h : a.testBit i = true ∨ b.testBit i = true) :
    (a ||| b).testBit i = true := by
  simp only [Nat.testBit_or]
  rcases h with ha | hb
  · simp [ha]
  · simp [hb]

/-! ### Nondeterministic / Undefined-Memory Model for `StoreAction.dontCare` (A-H4) -/

/-- Attachment cell value tracking indeterminate contents produced by `LoadAction.dontCare`
or `StoreAction.dontCare` (which may clobber DRAM on TBDR GPUs instead of preserving `mem`). -/
inductive CellVal where
  | undef
  | val (v : Nat)
  deriving Repr, DecidableEq, BEq

def evalPassND (mem : CellVal) (p : AbstractPass) : CellVal × CellVal :=
  let tile0 :=
    match p.loadAct with
    | .load => mem
    | .clear v => .val v
    | .dontCare => .undef
  let observed := if p.readsBeforeWrite then tile0 else .val 0
  let tile1 :=
    match p.writeVal with
    | some v => .val v
    | none => tile0
  let nextMem :=
    match p.storeAct with
    | .store => tile1
    | .dontCare => .undef
  (observed, nextMem)

def evalTwoSerialND (mem : CellVal) (p1 p2 : AbstractPass) : (CellVal × CellVal) × CellVal :=
  let (obs1, mem1) := evalPassND mem p1
  let (obs2, mem2) := evalPassND mem1 p2
  ((obs1, obs2), mem2)

def evalCoalescedPhysicalND (mem : CellVal) (p1 p2 : AbstractPass) (groupStore : StoreAction) :
    (CellVal × CellVal) × CellVal :=
  let tile0 :=
    match p1.loadAct with
    | .load => mem
    | .clear v => .val v
    | .dontCare => .undef
  let obs1 := if p1.readsBeforeWrite then tile0 else .val 0
  let tile1 :=
    match p1.writeVal with
    | some v => .val v
    | none => tile0
  let obs2 := if p2.readsBeforeWrite then tile1 else .val 0
  let tile2 :=
    match p2.writeVal with
    | some v => .val v
    | none => tile1
  let nextMem :=
    match groupStore with
    | .store => tile2
    | .dontCare => .undef
  ((obs1, obs2), nextMem)

/-- Replacing `StoreAction.store` with `.dontCare` on pass 1 is sound under the `.undef`
clobber model when pass 2 clears the attachment before reading. -/
theorem dontCare_store_refines_before_clear_nd (mem : CellVal) (p1 : AbstractPass) (cv : Nat)
    (p2 : AbstractPass) (hClear : p2.loadAct = .clear cv) :
    let (_, m1a) := evalPassND mem { p1 with storeAct := .dontCare }
    let (_, m1b) := evalPassND mem { p1 with storeAct := .store }
    evalPassND m1a p2 = evalPassND m1b p2 := by
  simp [evalPassND, hClear]

/-- Replacing `StoreAction.store` with `.dontCare` on pass 1 is sound under the `.undef`
clobber model when pass 2 loads `.dontCare`, does not read before writing, and overwrites
every pixel unconditionally. -/
theorem dontCare_store_refines_before_fullscreen_overwrite_nd
    (mem : CellVal) (p1 : AbstractPass) (p2 : AbstractPass) (v : Nat)
    (_hLoad : p2.loadAct = .dontCare) (hNoRead : p2.readsBeforeWrite = false)
    (hWrite : p2.writeVal = some v) :
    let (_, m1a) := evalPassND mem { p1 with storeAct := .dontCare }
    let (_, m1b) := evalPassND mem { p1 with storeAct := .store }
    evalPassND m1a p2 = evalPassND m1b p2 := by
  simp [evalPassND, hNoRead, hWrite]

/-- Coalescing two passes with `p1.storeAct = .store` and `p2.loadAct = .load` refines
serial execution under the `.undef` clobber model for both `p2.storeAct = .store` and
`p2.storeAct = .dontCare`. -/
theorem coalesced_physical_pass_refines_serial_nd (mem : CellVal) (p1 p2 : AbstractPass)
    (hStore1 : p1.storeAct = .store) (hLoad2 : p2.loadAct = .load) :
    evalCoalescedPhysicalND mem p1 p2 p2.storeAct = evalTwoSerialND mem p1 p2 := by
  cases h2 : p2.storeAct <;> simp [evalCoalescedPhysicalND, evalTwoSerialND, evalPassND, hStore1, hLoad2, h2]

/-- Negative control: adopting `p1.storeAct = .dontCare` when tail `p2` stores a concrete
value yields `.undef`, corrupting memory even when `p2.writeVal = mem`. -/
theorem buggy_coalesced_head_dontCare_corrupts_nd :
    let p1 : AbstractPass := { loadAct := .load, readsBeforeWrite := false, writeVal := some 1, storeAct := .dontCare }
    let p2 : AbstractPass := { loadAct := .load, readsBeforeWrite := false, writeVal := some 7, storeAct := .store }
    evalCoalescedPhysicalND (.val 7) p1 p2 p1.storeAct ≠ evalTwoSerialND (.val 7) p1 p2 := by
  decide

end Dxmt9Pass
