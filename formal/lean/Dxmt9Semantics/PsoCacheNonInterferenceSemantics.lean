/-!
# Dual-Path PSO Key Non-Interference, Archive Isolation & `DrawSnapshotCache` (`F-BACK-4.1`–`4.2`, `F-REC-1.1`)

Formal-First models and proofs for:
- `F-BACK-4.1`: Equivalence and completeness non-interference between
  `makeShaderVariantKey` and `makeDirectShaderVariantKey`, plus canonical collapse
  of inactive fog/alpha-test/sampleCount axes.
- `F-BACK-4.2`: `MTL4Archive` / `MTLBinaryArchive` persistence admission strictly
  excluding any diagnostic/debug override flag while admitting both production
  `Msl` and `DirectAir` backends in strictly disjoint namespaces.
- `F-REC-1.1`: `DrawSnapshotCache` / constant-bank slice cache non-interference —
  cache hits require matching wrap epoch, clean dirty state, and matching content
  identity, so any live constant mutation or ring wrap invalidates stale entries.
-/

namespace Dxmt9Semantics.PsoCacheNonInterference

-- ============================================================================
-- F-BACK-4.1: Dual-Path PSO Key Equivalence & Completeness Non-Interference
-- ============================================================================

structure DrawPipelineState where
  vsHash : Nat
  psIdentity : Nat
  declLayoutHash : Nat
  fvf : Nat
  clipPlaneMask : Nat
  depthFormat : Nat
  stencilFormat : Nat
  sampleCount : Nat
  multisampleMask : Nat
  adaptiveTessY : Nat
  pointSize : Nat
  fogAllowed : Bool
  fogActiveRaw : Bool
  fogConfigRaw : Nat
  alphaTestFuncRaw : Nat
  samplerLodBiasNonzero : Bool
  airBackend : Bool
  useStageIn : Bool
  vertexDescHash : Nat
  rt0Format : Nat
  blendEnabled : Bool
  colorWriteMask : Nat
  deriving DecidableEq, Repr

structure CanonicalPsoKey where
  vsHash : Nat
  psIdentity : Nat
  declLayoutHash : Nat
  fvf : Nat
  clipPlaneMask : Nat
  depthFormat : Nat
  stencilFormat : Nat
  sampleCount : Nat
  multisampleMaskActive : Bool
  alphaToCoverage : Bool
  fogActive : Bool
  fogConfig : Nat
  alphaTestFunc : Nat
  samplerLodBiasNonzero : Bool
  airBackend : Bool
  useStageIn : Bool
  vertexDescHash : Nat
  rt0Format : Nat
  blendEnabled : Bool
  colorWriteMask : Nat
  deriving DecidableEq, Repr

def canonicalSampleCount (sc : Nat) : Nat :=
  if sc == 0 then 1 else sc

def msMaskActive (sc rawMask : Nat) : Bool :=
  let csc := canonicalSampleCount sc
  if csc ≤ 1 then false
  else
    let allBits := if csc ≥ 32 then 0xFFFFFFFF else (1 <<< csc) - 1
    (rawMask &&& allBits) != allBits

def a2cActive (adaptiveTessY pointSize : Nat) : Bool :=
  adaptiveTessY == 0x434F5441 || adaptiveTessY == 0x314D3241 || pointSize == 0x314D3241

/-- Path A (`makeShaderVariantKey`) canonical projection. -/
def buildStandardPsoKey (s : DrawPipelineState) : CanonicalPsoKey :=
  let csc := canonicalSampleCount s.sampleCount
  { vsHash := s.vsHash
  , psIdentity := s.psIdentity
  , declLayoutHash := s.declLayoutHash
  , fvf := s.fvf
  , clipPlaneMask := s.clipPlaneMask
  , depthFormat := s.depthFormat
  , stencilFormat := s.stencilFormat
  , sampleCount := csc
  , multisampleMaskActive := msMaskActive csc s.multisampleMask
  , alphaToCoverage := a2cActive s.adaptiveTessY s.pointSize
  , fogActive := s.fogAllowed && s.fogActiveRaw
  , fogConfig := if s.fogAllowed then s.fogConfigRaw else 0
  , alphaTestFunc := s.alphaTestFuncRaw
  , samplerLodBiasNonzero := s.samplerLodBiasNonzero
  , airBackend := s.airBackend
  , useStageIn := s.useStageIn
  , vertexDescHash := if s.useStageIn then s.vertexDescHash else 0
  , rt0Format := s.rt0Format
  , blendEnabled := s.rt0Format != 0 && s.blendEnabled
  , colorWriteMask := if s.rt0Format != 0 then s.colorWriteMask &&& 0xF else 0
  }

/-- Path B (`makeDirectShaderVariantKey`) canonical projection. -/
def buildDirectPsoKey (s : DrawPipelineState) : CanonicalPsoKey :=
  let csc := max 1 s.sampleCount
  { vsHash := s.vsHash
  , psIdentity := s.psIdentity
  , declLayoutHash := s.declLayoutHash
  , fvf := s.fvf
  , clipPlaneMask := s.clipPlaneMask
  , depthFormat := s.depthFormat
  , stencilFormat := s.stencilFormat
  , sampleCount := csc
  , multisampleMaskActive := msMaskActive csc s.multisampleMask
  , alphaToCoverage := a2cActive s.adaptiveTessY s.pointSize
  , fogActive := s.fogAllowed && s.fogActiveRaw
  , fogConfig := if s.fogAllowed then s.fogConfigRaw else 0
  , alphaTestFunc := s.alphaTestFuncRaw
  , samplerLodBiasNonzero := s.samplerLodBiasNonzero
  , airBackend := s.airBackend
  , useStageIn := s.useStageIn
  , vertexDescHash := if s.useStageIn then s.vertexDescHash else 0
  , rt0Format := s.rt0Format
  , blendEnabled := s.rt0Format != 0 && s.blendEnabled
  , colorWriteMask := if s.rt0Format != 0 then s.colorWriteMask &&& 0xF else 0
  }

/-- Observable compiled Metal PSO behavior depends ONLY on the canonicalized axes. -/
def compiledPsoBehavior (s : DrawPipelineState) : CanonicalPsoKey :=
  buildStandardPsoKey s

/-- Negative control: buggy key dropping `airBackend` (causes MSL ↔ Direct AIR collision). -/
def buggyPsoKeyOmittingBackend (s : DrawPipelineState) : CanonicalPsoKey :=
  { buildStandardPsoKey s with airBackend := false }

-- ============================================================================
-- F-BACK-4.2: Archive Diagnostic-Variant Exclusion & Backend Isolation
-- ============================================================================

structure DebugEnvFlags where
  trimUnusedVaryings : Bool
  forceFullscreenVertex : Bool
  flipTranslatedVertexY : Bool
  forceFragmentShaderColor : Bool
  disableAlphaTest : Bool
  disableFog : Bool
  forceTextureWhite : Bool
  forceSampledDepthWhite : Bool
  hasFragmentMode : Bool
  forcePixelVFlip : Bool
  debugFfpUv : Bool
  debugFfpTexture : Bool
  debugFfpAlpha : Bool
  deriving DecidableEq, Repr

def defaultDebugEnvFlags : DebugEnvFlags :=
  { trimUnusedVaryings := true
  , forceFullscreenVertex := false
  , flipTranslatedVertexY := false
  , forceFragmentShaderColor := false
  , disableAlphaTest := false
  , disableFog := false
  , forceTextureWhite := false
  , forceSampledDepthWhite := false
  , hasFragmentMode := false
  , forcePixelVFlip := false
  , debugFfpUv := false
  , debugFfpTexture := false
  , debugFfpAlpha := false
  }

/-- Archive persistence gate (`R-BACK-3.11`, `F-BACK-4.2`):
    admits ONLY clean production environments; strictly orthogonal to `airBackend`. -/
def isProductionArchiveEligible (flags : DebugEnvFlags) (_airBackend : Bool) : Bool :=
  flags.trimUnusedVaryings &&
  !flags.forceFullscreenVertex &&
  !flags.flipTranslatedVertexY &&
  !flags.forceFragmentShaderColor &&
  !flags.disableAlphaTest &&
  !flags.disableFog &&
  !flags.forceTextureWhite &&
  !flags.forceSampledDepthWhite &&
  !flags.hasFragmentMode &&
  !flags.forcePixelVFlip &&
  !flags.debugFfpUv &&
  !flags.debugFfpTexture &&
  !flags.debugFfpAlpha

def isProductionArchiveEligibleFlat
    (trimUnusedVaryings forceFullscreenVertex flipTranslatedVertexY
     forceFragmentShaderColor disableAlphaTest disableFog
     forceTextureWhite forceSampledDepthWhite hasFragmentMode
     forcePixelVFlip debugFfpUv debugFfpTexture debugFfpAlpha : Bool) : Bool :=
  isProductionArchiveEligible
    { trimUnusedVaryings := trimUnusedVaryings
    , forceFullscreenVertex := forceFullscreenVertex
    , flipTranslatedVertexY := flipTranslatedVertexY
    , forceFragmentShaderColor := forceFragmentShaderColor
    , disableAlphaTest := disableAlphaTest
    , disableFog := disableFog
    , forceTextureWhite := forceTextureWhite
    , forceSampledDepthWhite := forceSampledDepthWhite
    , hasFragmentMode := hasFragmentMode
    , forcePixelVFlip := forcePixelVFlip
    , debugFfpUv := debugFfpUv
    , debugFfpTexture := debugFfpTexture
    , debugFfpAlpha := debugFfpAlpha
    } false

def archiveBackendNamespace (airBackend : Bool) : Nat :=
  if airBackend then 1 else 0

/-- Negative control: buggy archive gate that wrongly poisons `DirectAir`. -/
def buggyArchiveGateRejectingAir (flags : DebugEnvFlags) (airBackend : Bool) : Bool :=
  !airBackend && isProductionArchiveEligible flags airBackend

-- ============================================================================
-- F-REC-1.1: `DrawSnapshotCache` Constant-Identity Non-Interference
-- ============================================================================

/-- Constant-bank / draw-snapshot cache hit predicate (`R-CORE-11.19`). -/
def snapshotCacheEntryValid (entryEpoch curEpoch entryHash curHash : Nat) (dirty : Bool) : Bool :=
  !dirty && entryEpoch == curEpoch && entryHash == curHash

/-- Negative control: buggy cache check ignoring `wrapEpoch`. -/
def buggySnapshotCacheIgnoringEpoch (_entryEpoch _curEpoch entryHash curHash : Nat)
    (dirty : Bool) : Bool :=
  !dirty && entryHash == curHash

-- ============================================================================
-- Core-Only Theorems (`F-BACK-4.1`–`4.2`, `F-REC-1.1`)
-- ============================================================================

/-- Theorem 1 (`F-BACK-4.1`): `makeShaderVariantKey` and `makeDirectShaderVariantKey`
    produce identical canonical keys for ALL draw states. -/
theorem dual_path_pso_key_equivalence (s : DrawPipelineState) :
    buildStandardPsoKey s = buildDirectPsoKey s := by
  unfold buildStandardPsoKey buildDirectPsoKey canonicalSampleCount
  have hsc : (if s.sampleCount == 0 then 1 else s.sampleCount) = max 1 s.sampleCount := by
    cases s.sampleCount with
    | zero => rfl
    | succ n =>
      have h1 : (n + 1 == 0) = false := by simp
      rw [h1]
      simp only [Bool.false_eq_true, ↓reduceIte]
      omega
  rw [hsc]

/-- Theorem 2 (`F-BACK-4.1`): PSO key non-interference (`key(s1) = key(s2) →
    compiledPso(s1) = compiledPso(s2)`) and canonical collapse of inactive axes
    (`fogAllowed = false` collapses `fogActive`/`fogConfig`; `rt0Format = 0` collapses
    blend/writeMask; `useStageIn = false` collapses `vertexDescHash`). -/
theorem pso_key_non_interference_and_canonical_collapse (s1 s2 : DrawPipelineState) :
    (buildDirectPsoKey s1 = buildDirectPsoKey s2 →
      compiledPsoBehavior s1 = compiledPsoBehavior s2) ∧
    (s1.fogAllowed = false →
      (buildStandardPsoKey s1).fogActive = false ∧ (buildStandardPsoKey s1).fogConfig = 0) ∧
    (s1.rt0Format = 0 →
      (buildStandardPsoKey s1).blendEnabled = false ∧ (buildStandardPsoKey s1).colorWriteMask = 0) ∧
    (s1.useStageIn = false → (buildStandardPsoKey s1).vertexDescHash = 0) := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · intro h
    unfold compiledPsoBehavior
    rw [dual_path_pso_key_equivalence s1, dual_path_pso_key_equivalence s2]
    exact h
  · intro hf; simp [buildStandardPsoKey, hf]
  · intro hr; simp [buildStandardPsoKey, hr]
  · intro hu; simp [buildStandardPsoKey, hu]

/-- Theorem 3 (`F-BACK-4.1` negative control): Omitting `airBackend` from the PSO key
    collides distinct `Msl` and `DirectAir` pipelines. -/
theorem buggy_pso_key_omitting_air_backend_refuted :
    let sMsl : DrawPipelineState :=
      ⟨1, 2, 3, 4, 0, 0, 0, 1, 0xFF, 0, 0, false, false, 0, 0, false, false, false, 0, 80, false, 15⟩
    let sAir : DrawPipelineState := { sMsl with airBackend := true }
    buggyPsoKeyOmittingBackend sMsl = buggyPsoKeyOmittingBackend sAir ∧
    compiledPsoBehavior sMsl ≠ compiledPsoBehavior sAir := by
  decide

/-- Theorem 4 (`F-BACK-4.2`): Archive persistence holds iff `flags = defaultDebugEnvFlags`,
    holds for BOTH `Msl` and `DirectAir`, and partitions their archive namespaces disjointly. -/
theorem archive_excludes_diagnostics_and_partitions_backends
    (flags : DebugEnvFlags) (air : Bool) :
    (isProductionArchiveEligible flags air = true ↔ flags = defaultDebugEnvFlags) ∧
    archiveBackendNamespace false ≠ archiveBackendNamespace true := by
  constructor
  · cases flags
    unfold isProductionArchiveEligible defaultDebugEnvFlags
    simp only [Bool.and_eq_true, Bool.not_eq_true']
    constructor
    · intro h
      rcases h with ⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨h1, h2⟩, h3⟩, h4⟩, h5⟩, h6⟩, h7⟩, h8⟩, h9⟩, h10⟩, h11⟩, h12⟩, h13⟩
      simp [h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13]
    · intro heq
      cases heq
      decide
  · decide

/-- Theorem 5 (`F-BACK-4.2` negative control): Poisoning `DirectAir` archive persistence
    rejects clean production Direct AIR pipelines. -/
theorem buggy_archive_gate_rejecting_air_refuted :
    isProductionArchiveEligible defaultDebugEnvFlags true = true ∧
    buggyArchiveGateRejectingAir defaultDebugEnvFlags true = false := by
  decide

/-- Theorem 6 (`F-REC-1.1`): Under collision-free snapshot identity (`hashFn`), a valid
    `DrawSnapshotCache` hit implies identical emitted constant snapshots. -/
theorem snapshot_cache_hit_implies_identical_snapshot {Snap : Type}
    (hashFn : Snap → Nat) (hInj : ∀ a b, hashFn a = hashFn b → a = b)
    (s1 s2 : Snap) (e1 e2 : Nat) (dirty : Bool) :
    snapshotCacheEntryValid e1 e2 (hashFn s1) (hashFn s2) dirty = true →
      s1 = s2 ∧ e1 = e2 ∧ dirty = false := by
  intro h
  unfold snapshotCacheEntryValid at h
  simp only [Bool.and_eq_true, Bool.not_eq_true', beq_iff_eq] at h
  exact ⟨hInj s1 s2 h.2, h.1.2, h.1.1⟩

/-- Theorem 7 (`F-REC-1.1`): Any live constant mutation (`dirty = true` or changed hash)
    or ring wrap (`curEpoch = entryEpoch + 1`) strictly invalidates cached entries. -/
theorem snapshot_cache_invalidated_by_dirty_hash_or_wrap (ep h1 h2 : Nat) :
    snapshotCacheEntryValid ep ep h1 h1 true = false ∧
    snapshotCacheEntryValid ep (ep + 1) h1 h1 false = false ∧
    (h1 ≠ h2 → snapshotCacheEntryValid ep ep h1 h2 false = false) := by
  refine ⟨by simp [snapshotCacheEntryValid], ?_, ?_⟩
  · unfold snapshotCacheEntryValid
    have hne : (ep == ep + 1) = false := by simp
    simp [hne]
  · intro hne
    unfold snapshotCacheEntryValid
    have hb : (h1 == h2) = false := by simp [hne]
    simp [hb]

/-- Theorem 8 (`F-REC-1.1` negative control): Ignoring `wrapEpoch` produces a false cache
    hit on a recycled ring slice after wraparound. -/
theorem buggy_snapshot_cache_ignoring_wrap_epoch_refuted :
    snapshotCacheEntryValid 1 2 42 42 false = false ∧
    buggySnapshotCacheIgnoringEpoch 1 2 42 42 false = true := by
  decide

-- ============================================================================
-- Wave 2 (W2.3): Archive Compaction, Milestone & Remediation Policies
-- ============================================================================

def shouldEnableSessionCompaction (explicitRequest : Bool)
    (populatedDeltaSlots maxDeltaSlots : UInt32)
    (totalDeltaBytes baseBytes : UInt64) : Bool :=
  let byteTriggerMinSlots : UInt32 :=
    if maxDeltaSlots >= 2 then maxDeltaSlots / 2 else 1
  if explicitRequest then true
  else if populatedDeltaSlots >= maxDeltaSlots && totalDeltaBytes > 0 then true
  else if populatedDeltaSlots >= byteTriggerMinSlots &&
          baseBytes > 0 && totalDeltaBytes >= baseBytes then true
  else false

def shouldCommitCompactedBase (compactionSessionActive : Bool)
    (capturedPipelines minCapturedForCommit : UInt64) : Bool :=
  compactionSessionActive && capturedPipelines > 0 && capturedPipelines >= minCapturedForCommit

def compactedBaseMinBytes (existingBaseBytes maxExistingDeltaBytes
    minRetentionPercent : UInt64) : UInt64 :=
  let peakExisting :=
    if existingBaseBytes >= maxExistingDeltaBytes then existingBaseBytes
    else maxExistingDeltaBytes
  if minRetentionPercent == 0 then 0
  else if minRetentionPercent >= 100 then peakExisting
  else (peakExisting / 100) * minRetentionPercent +
       ((peakExisting % 100) * minRetentionPercent) / 100

def compactionMinCapturedForCommit
    (minCapturedBase existingBasePsoCount maxExistingDeltaPsoCount
     existingBaseBytes maxExistingDeltaBytes minRetentionPercent : UInt64) : UInt64 :=
  let peakPso :=
    if existingBasePsoCount >= maxExistingDeltaPsoCount then existingBasePsoCount
    else maxExistingDeltaPsoCount
  let psoFloor :=
    if peakPso == 0 then
      compactedBaseMinBytes existingBaseBytes maxExistingDeltaBytes minRetentionPercent / 32768
    else if minRetentionPercent == 0 then 0
    else if minRetentionPercent >= 100 then peakPso
    else (peakPso / 100) * minRetentionPercent +
         ((peakPso % 100) * minRetentionPercent) / 100
  if psoFloor > minCapturedBase then psoFloor else minCapturedBase

def shouldPromoteCompactedBaseBytes (candidateBytes existingBaseBytes maxExistingDeltaBytes
    minRetentionPercent : UInt64) : Bool :=
  candidateBytes > 0 &&
    candidateBytes >= compactedBaseMinBytes existingBaseBytes maxExistingDeltaBytes minRetentionPercent

def shouldMilestoneSave (savePoisoned : Bool)
    (presentCount lastNewEntryPresent entriesAddedThisSession entriesAddedAtLastSave
     savesPerformed presentMilestone quiescencePresents reArmBatchEntries : UInt64) : Bool :=
  if savePoisoned then false
  else if entriesAddedThisSession == entriesAddedAtLastSave then false
  else if entriesAddedThisSession < entriesAddedAtLastSave then false
  else if presentCount < presentMilestone then false
  else if presentCount < lastNewEntryPresent then false
  else if (presentCount - lastNewEntryPresent) < quiescencePresents then false
  else if savesPerformed == 0 then true
  else if savesPerformed == 1 then
    (entriesAddedThisSession - entriesAddedAtLastSave) >= reArmBatchEntries
  else false

inductive ArchiveRemediationAction where
  | None
  | WriteAbiStamp
  | RenameOutdated
  | RenameCorrupt
  deriving DecidableEq, Repr

/-- `failureKind`: 0 = none/other, 1 = corrupt, 2 = schema mismatch. -/
def classifyArchiveRemediation (fileExists fileTooSmall abiStampPresent abiMatches
    loadSucceeded : Bool) (failureKind : UInt32) : ArchiveRemediationAction :=
  if !fileExists then .None
  else if fileTooSmall then .RenameCorrupt
  else if abiStampPresent && !abiMatches then .RenameOutdated
  else if failureKind == 1 then .RenameCorrupt
  else if failureKind == 2 then .RenameOutdated
  else if !abiStampPresent && loadSucceeded then .WriteAbiStamp
  else .None

theorem milestone_save_poisoned_never_saves
    (pc lnep eas eal sp pm qp rb : UInt64) :
    shouldMilestoneSave true pc lnep eas eal sp pm qp rb = false := by
  simp [shouldMilestoneSave]

theorem milestone_save_bounded_at_two
    (poison : Bool) (pc lnep eas eal sp pm qp rb : UInt64) (hGe : sp >= 2) :
    shouldMilestoneSave poison pc lnep eas eal sp pm qp rb = false := by
  have h0 : (sp == 0) = false := by
    have : sp ≠ 0 := by intro h; subst h; exact absurd hGe (by decide)
    simp [this]
  have h1 : (sp == 1) = false := by
    have : sp ≠ 1 := by intro h; subst h; exact absurd hGe (by decide)
    simp [this]
  unfold shouldMilestoneSave
  split <;> try rfl
  split <;> try rfl
  split <;> try rfl
  split <;> try rfl
  split <;> try rfl
  split <;> try rfl
  simp [h0, h1]

theorem compacted_base_requires_active_and_coverage
    (act : Bool) (cap minCap : UInt64) :
    shouldCommitCompactedBase act cap minCap = true →
      act = true ∧ cap > 0 ∧ cap >= minCap := by
  intro h
  unfold shouldCommitCompactedBase at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  exact ⟨h.1.1, h.1.2, h.2⟩

theorem compacted_base_bytes_zero_candidate_rejected
    (eb md pct : UInt64) :
    shouldPromoteCompactedBaseBytes 0 eb md pct = false := by
  simp [shouldPromoteCompactedBaseBytes]

theorem compacted_base_bytes_fresh_allows_nonzero
    (cand pct : UInt64) (hPos : cand > 0) :
    shouldPromoteCompactedBaseBytes cand 0 0 pct = true := by
  have hMin : compactedBaseMinBytes 0 0 pct = 0 := by
    unfold compactedBaseMinBytes
    simp
  unfold shouldPromoteCompactedBaseBytes
  rw [hMin]
  simp [hPos]

theorem compacted_base_bytes_requires_retention
    (cand eb md pct : UInt64) :
    shouldPromoteCompactedBaseBytes cand eb md pct = true →
      cand > 0 ∧ cand >= compactedBaseMinBytes eb md pct := by
  intro h
  unfold shouldPromoteCompactedBaseBytes at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  exact h

theorem compacted_base_bytes_blocks_menu_truncation :
    shouldPromoteCompactedBaseBytes 205808 2460000 0 50 = false ∧
    shouldPromoteCompactedBaseBytes 205808 205808 2097152 50 = false ∧
    shouldPromoteCompactedBaseBytes 2100000 205808 2097152 50 = true := by
  decide

theorem compaction_deferred_below_half_delta_slots
    (pop maxS : UInt32) (totD baseB : UInt64)
    (hMax : maxS >= 4) (hPop : pop < maxS / 2) :
    shouldEnableSessionCompaction false pop maxS totD baseB = false := by
  unfold shouldEnableSessionCompaction
  have hge2 : maxS >= 2 := by
    have : (2 : UInt32) ≤ 4 := by decide
    exact UInt32.le_trans this hMax
  have hnotFull : ¬ (pop >= maxS) := by
    intro h
    have hHalfLt : maxS / 2 < maxS := by
      rw [UInt32.lt_iff_toNat_lt, UInt32.toNat_div]
      have hm : 4 ≤ maxS.toNat := by simpa [UInt32.le_iff_toNat_le] using hMax
      change maxS.toNat / 2 < maxS.toNat
      omega
    have h1 : pop.toNat < maxS.toNat :=
      Nat.lt_trans (by simpa [UInt32.lt_iff_toNat_lt] using hPop)
        (by simpa [UInt32.lt_iff_toNat_lt] using hHalfLt)
    have h2 : maxS.toNat ≤ pop.toNat := by simpa [UInt32.le_iff_toNat_le] using h
    omega
  have hnotHalf : ¬ (pop >= maxS / 2) := by
    intro h
    have h1 : pop.toNat < (maxS / 2).toNat := by simpa [UInt32.lt_iff_toNat_lt] using hPop
    have h2 : (maxS / 2).toNat ≤ pop.toNat := by simpa [UInt32.le_iff_toNat_le] using h
    omega
  simp [hge2, hnotFull, hnotHalf]

private theorem u64_max_ge_right (a b : UInt64) :
    (if a > b then a else b) >= b := by
  by_cases h : a > b
  · simp only [h, ↓reduceIte]; exact UInt64.le_of_lt h
  · simp only [h, ↓reduceIte]; exact UInt64.le_refl b

theorem compaction_min_captured_ge_base
    (minBase bp dp bb db pct : UInt64) :
    compactionMinCapturedForCommit minBase bp dp bb db pct >= minBase := by
  unfold compactionMinCapturedForCommit
  exact u64_max_ge_right _ minBase

theorem compaction_min_captured_scales_with_pso_count :
    compactionMinCapturedForCommit 8 100 500 0 0 50 = 250 ∧
    compactionMinCapturedForCommit 8 2 2 0 0 50 = 8 ∧
    compactionMinCapturedForCommit 8 0 0 356000 896000 50 = 13 := by
  decide

theorem remediation_never_quarantines_missing_file
    (ts ap am ls : Bool) (fk : UInt32) :
    classifyArchiveRemediation false ts ap am ls fk = .None := by
  simp [classifyArchiveRemediation]

end Dxmt9Semantics.PsoCacheNonInterference
