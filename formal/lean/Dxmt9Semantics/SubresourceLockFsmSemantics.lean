import Dxmt9Rings.RenameRing

/-!
# PE Subresource Lock FSM & Tagged Buffer Backing Mode (`F-CORE-1`, Wave 4 Part 1)

Single Lean 4 SSOT unifying:
1. PE `LockRect` / `UnlockRect` across 2D textures, cube faces, 2D-owned
   surfaces, cube-owned surfaces, and standalone surfaces (replacing three
   divergent boolean-flag implementations and fixing the cube `READONLY`
   autogen-dirty bug and stale UMA-commit-failure slot fields).
2. Provider subresource dirty-box gating, `(slice, mip)` decoding, and
   `deferredBacking` eligibility (unifying `dxmt9c_texture_lock_rect` and
   `dxmt9c_surface_lock_rect`).
3. Tagged `PeBufferLockMode` / `ProviderBufferLockMode` drain & readback
   planning.
-/

namespace Dxmt9Semantics.SubresourceLockFsm

def kD3DPoolDefault : Nat := 0
def kD3DPoolManaged : Nat := 1
def kD3DPoolSystemMem : Nat := 2
def kD3DPoolScratch : Nat := 3

def kD3DUsageRenderTarget : Nat := 0x00000001
def kD3DUsageDepthStencil : Nat := 0x00000002
def kD3DUsageDynamic : Nat := 0x00000200

def kD3DLockReadOnly : Nat := 0x00000010
def kD3DLockNoOverwrite : Nat := 0x00001000
def kD3DLockDiscard : Nat := 0x00002000
def kD3DLockNoDirtyUpdate : Nat := 0x00008000

inductive SubresourceLockTag where
  | idle
  | bridgeLocked
  | umaLocked
  | userMemoryLocked
  | dcActive
  deriving Repr, DecidableEq, BEq

inductive PeSubresourceKind where
  | texture2D
  | cubeFace
  | texture2DSurface
  | cubeSurface
  | standaloneSurface
  deriving Repr, DecidableEq, BEq

inductive PeSubresourceLockRoute where
  | reject
  | userMemory
  | tryUmaFastPath
  | bridge
  deriving Repr, DecidableEq, BEq

inductive PeSubresourceFlushKind where
  | none
  | fullRecorderFlush
  | textureHazardFlush
  | surfaceHazardFlush
  deriving Repr, DecidableEq, BEq

inductive PeSubresourceUnlockRoute where
  | rejectInvalidCall
  | noopOk
  | userMemory
  | umaCommit
  | bridge
  deriving Repr, DecidableEq, BEq

structure PeSubresourceLockPlan where
  rejectInvalidCall : Bool := false
  effectiveFlags : Nat := 0
  route : PeSubresourceLockRoute := .reject
  bridgeFlush : PeSubresourceFlushKind := .none
  clearPendingUmaSync : Bool := false
  deriving Repr, DecidableEq, BEq

structure PeSubresourceUnlockPlan where
  route : PeSubresourceUnlockRoute := .rejectInvalidCall
  bridgeFlush : PeSubresourceFlushKind := .none
  markAutogenDirty : Bool := false
  acceptRedundantBridgeInvalidCallAsOk : Bool := false
  nextStateOnFailure : SubresourceLockTag := .idle
  deriving Repr, DecidableEq, BEq

def isSurfaceKind (kind : PeSubresourceKind) : Bool :=
  match kind with
  | .texture2DSurface | .cubeSurface | .standaloneSurface => true
  | .texture2D | .cubeFace => false

def isTextureOwnedKind (kind : PeSubresourceKind) : Bool :=
  match kind with
  | .standaloneSurface => false
  | .texture2D | .cubeFace | .texture2DSurface | .cubeSurface => true

def applyInitialManagedLockRule (kind : PeSubresourceKind) (haveDesc : Bool)
    (written : Bool) (isFullExtent : Bool) (pool : Nat) (flags : Nat)
    (writableInitialManagedLock : Bool) : Nat :=
  let eligibleKind :=
    match kind with
    | .texture2D | .texture2DSurface => true
    | .cubeFace | .cubeSurface | .standaloneSurface => false
  if haveDesc && eligibleKind && writableInitialManagedLock && !written &&
     isFullExtent && pool == kD3DPoolManaged && flags == kD3DLockReadOnly then
    0
  else
    flags

def planPeSubresourceLock (kind : PeSubresourceKind) (curState : SubresourceLockTag)
    (hasUserMemory hasWireObject haveDesc isRtOrDs : Bool) (pool usage : Nat)
    (isFullExtent : Bool) (sanitizedFlags : Nat) (sanitizeOk defaultPoolAllowed : Bool)
    (written allowUmaFastPath writableInitialManagedLock hasPendingUmaUpload
     umaUploadCompleted : Bool) : PeSubresourceLockPlan :=
  match curState with
  | .bridgeLocked | .umaLocked | .userMemoryLocked | .dcActive =>
    { rejectInvalidCall := true
    , effectiveFlags := 0
    , route := .reject
    , bridgeFlush := .none
    , clearPendingUmaSync := false }
  | .idle =>
    let texOwned := isTextureOwnedKind kind
    let surfKind := isSurfaceKind kind
    if texOwned && haveDesc && !defaultPoolAllowed then
      { rejectInvalidCall := true
      , effectiveFlags := 0
      , route := .reject
      , bridgeFlush := .none
      , clearPendingUmaSync := false }
    else if hasUserMemory && surfKind then
      { rejectInvalidCall := false
      , effectiveFlags := sanitizedFlags
      , route := .userMemory
      , bridgeFlush := .none
      , clearPendingUmaSync := false }
    else if haveDesc && !sanitizeOk then
      { rejectInvalidCall := true
      , effectiveFlags := 0
      , route := .reject
      , bridgeFlush := .none
      , clearPendingUmaSync := false }
    else if hasUserMemory then
      { rejectInvalidCall := false
      , effectiveFlags := sanitizedFlags
      , route := .userMemory
      , bridgeFlush := .none
      , clearPendingUmaSync := false }
    else
      let effFlags :=
        applyInitialManagedLockRule kind haveDesc written isFullExtent pool sanitizedFlags
          writableInitialManagedLock
      let isDiscard := (effFlags &&& kD3DLockDiscard) != 0
      let isReadOnly := (effFlags &&& kD3DLockReadOnly) != 0
      let umaPoolOk :=
        pool == kD3DPoolManaged ||
        (pool == kD3DPoolDefault && (usage &&& kD3DUsageDynamic) != 0)
      let umaEligible :=
        allowUmaFastPath && texOwned && hasWireObject && haveDesc && !isRtOrDs &&
        isFullExtent && !isReadOnly && (!written || isDiscard) && umaPoolOk
      if umaEligible then
        { rejectInvalidCall := false
        , effectiveFlags := effFlags
        , route := .tryUmaFastPath
        , bridgeFlush := .none
        , clearPendingUmaSync := false }
      else
        let stillPending := hasPendingUmaUpload && !umaUploadCompleted
        let isDefaultOffscreenPlain :=
          !texOwned && haveDesc && !isRtOrDs && pool == kD3DPoolDefault
        let needFullFlush := isRtOrDs || isDefaultOffscreenPlain || stillPending
        let flushKind :=
          if needFullFlush then
            .fullRecorderFlush
          else if texOwned && hasWireObject then
            .textureHazardFlush
          else
            .none
        let clearPending := hasPendingUmaUpload && (umaUploadCompleted || needFullFlush)
        { rejectInvalidCall := false
        , effectiveFlags := effFlags
        , route := .bridge
        , bridgeFlush := flushKind
        , clearPendingUmaSync := clearPending }

def planPeSubresourceUnlock (kind : PeSubresourceKind) (curState : SubresourceLockTag)
    (hasUserMemory isLevel0 : Bool) (lockFlags pool : Nat)
    (useSurfaceHazardFlush : Bool) : PeSubresourceUnlockPlan :=
  match curState with
  | .dcActive =>
    { route := .rejectInvalidCall
    , bridgeFlush := .none
    , markAutogenDirty := false
    , acceptRedundantBridgeInvalidCallAsOk := false
    , nextStateOnFailure := .dcActive }
  | .umaLocked =>
    let texOwned := isTextureOwnedKind kind
    let writable := (lockFlags &&& kD3DLockReadOnly) == 0
    { route := .umaCommit
    , bridgeFlush := .none
    , markAutogenDirty := texOwned && isLevel0 && writable
    , acceptRedundantBridgeInvalidCallAsOk := false
    , nextStateOnFailure := .idle }
  | .userMemoryLocked =>
    let texOwned := isTextureOwnedKind kind
    let writable := (lockFlags &&& kD3DLockReadOnly) == 0
    { route := .userMemory
    , bridgeFlush := .none
    , markAutogenDirty := texOwned && isLevel0 && writable
    , acceptRedundantBridgeInvalidCallAsOk := false
    , nextStateOnFailure := .idle }
  | .idle =>
    if hasUserMemory then
      match kind with
      | .texture2DSurface | .texture2D =>
        { route := .noopOk
        , bridgeFlush := .none
        , markAutogenDirty := false
        , acceptRedundantBridgeInvalidCallAsOk := false
        , nextStateOnFailure := .idle }
      | .cubeFace | .cubeSurface | .standaloneSurface =>
        { route := .rejectInvalidCall
        , bridgeFlush := .none
        , markAutogenDirty := false
        , acceptRedundantBridgeInvalidCallAsOk := false
        , nextStateOnFailure := .idle }
    else
      match kind with
      | .texture2DSurface =>
        { route := .bridge
        , bridgeFlush := if useSurfaceHazardFlush then .surfaceHazardFlush else .textureHazardFlush
        , markAutogenDirty := false
        , acceptRedundantBridgeInvalidCallAsOk := true
        , nextStateOnFailure := .idle }
      | .texture2D =>
        { route := .bridge
        , bridgeFlush := .textureHazardFlush
        , markAutogenDirty := false
        , acceptRedundantBridgeInvalidCallAsOk := true
        , nextStateOnFailure := .idle }
      | .cubeFace =>
        { route := .bridge
        , bridgeFlush := .textureHazardFlush
        , markAutogenDirty := false
        , acceptRedundantBridgeInvalidCallAsOk := false
        , nextStateOnFailure := .idle }
      | .cubeSurface | .standaloneSurface =>
        { route := .rejectInvalidCall
        , bridgeFlush := .none
        , markAutogenDirty := false
        , acceptRedundantBridgeInvalidCallAsOk := false
        , nextStateOnFailure := .idle }
  | .bridgeLocked =>
    let texOwned := isTextureOwnedKind kind
    let writable := (lockFlags &&& kD3DLockReadOnly) == 0
    let cpuPoolMayWrite := pool == kD3DPoolSystemMem || pool == kD3DPoolScratch
    let skipFlush := !writable && !cpuPoolMayWrite
    let flushKind :=
      if skipFlush then
        .none
      else if useSurfaceHazardFlush then
        .surfaceHazardFlush
      else
        .textureHazardFlush
    let acceptRedundant :=
      match kind with
      | .texture2DSurface | .texture2D => true
      | .cubeFace | .cubeSurface | .standaloneSurface => false
    { route := .bridge
    , bridgeFlush := flushKind
    , markAutogenDirty := texOwned && isLevel0 && writable
    , acceptRedundantBridgeInvalidCallAsOk := acceptRedundant
    , nextStateOnFailure := .bridgeLocked }

/-! ### Provider Subresource Helpers -/

def isWriteDirtySubresourceLock (flags : Nat) : Bool :=
  (flags &&& (kD3DLockReadOnly ||| kD3DLockNoDirtyUpdate)) == 0

def subresourceSliceForLevel (isCube : Bool) (level levels : Nat) : Nat :=
  if isCube && levels > 0 then level / levels else 0

def subresourceMipForLevel (isCube : Bool) (level levels : Nat) : Nat :=
  if isCube && levels > 0 then level % levels else level

def canUseDeferredSubresourceBacking
    (wow64 isReadOnly isFullRect hasOwnerTex palettized sharedOpened everAdmitted
     isRtOrDs levelLt64 levelWritten promoted allocated requiresShadow : Bool) : Bool :=
  wow64 && !isReadOnly && isFullRect && hasOwnerTex && !palettized &&
  !sharedOpened && !everAdmitted && !isRtOrDs && levelLt64 && !levelWritten &&
  !promoted && !allocated && requiresShadow

/-! ### Tagged Buffer Lock / Backing Mode Planning -/

inductive PeBufferLockMode where
  | none
  | readonlyCache
  | directRing
  | stagedDynamic
  | syncBackend
  | dynamicMirror
  deriving Repr, DecidableEq, BEq

def clampedRangeEnd (off size bufSize : Nat) : Nat :=
  if off >= bufSize then bufSize
  else if size >= bufSize - off then bufSize
  else off + size

def advancePeBufferValidEnd (prevValidEnd off size bufSize : Nat) (isDiscard : Bool) : Nat :=
  let lockEnd := clampedRangeEnd off size bufSize
  if isDiscard then lockEnd
  else if prevValidEnd >= lockEnd then
    (if prevValidEnd <= bufSize then prevValidEnd else bufSize)
  else lockEnd

inductive PeDirectRingLockAction where
  | none
  | readActiveSlab
  | writeActiveSlabNoOverwrite
  | rotateRetiredSlabDiscard
  | rotateRetiredSlabSyncWrite
  deriving Repr, DecidableEq, BEq

def kPeDirectRingWarmupWrites : Nat := 1

/-- Filter out 1-shot `D3DUSAGE_DYNAMIC` buffers by deferring the DirectRing
    probe until a buffer has already observed at least `kPeDirectRingWarmupWrites`
    prior writable locks. Read-only locks and already-probed buffers never probe. -/
def shouldProbePeDirectRing (alreadyProbed : Bool) (sanitizedLockFlags : Nat)
    (priorWritableLocks : Nat) : Bool :=
  !alreadyProbed && (sanitizedLockFlags &&& kD3DLockReadOnly) == 0 &&
  priorWritableLocks >= kPeDirectRingWarmupWrites

theorem shouldProbePeDirectRing_filters_oneshot (alreadyProbed : Bool) (flags : Nat) :
    shouldProbePeDirectRing alreadyProbed flags 0 = false := by
  unfold shouldProbePeDirectRing kPeDirectRingWarmupWrites
  simp

theorem shouldProbePeDirectRing_never_readonly (alreadyProbed : Bool) (flags prior : Nat)
    (hRo : (flags &&& kD3DLockReadOnly) ≠ 0) :
    shouldProbePeDirectRing alreadyProbed flags prior = false := by
  have hEqF : ((flags &&& kD3DLockReadOnly) == 0) = false := beq_false_of_ne hRo
  unfold shouldProbePeDirectRing
  simp [hEqF]

theorem shouldProbePeDirectRing_enables_second_writable (flags prior : Nat)
    (hNotRo : (flags &&& kD3DLockReadOnly) = 0)
    (hPrior : prior >= kPeDirectRingWarmupWrites) :
    shouldProbePeDirectRing false flags prior = true := by
  unfold shouldProbePeDirectRing
  simp [hNotRo, hPrior]

def planPeDirectRingLock (pool usage : Nat) (sizeOk ringEnabled ringActive : Bool)
    (sanitizedLockFlags : Nat) : PeDirectRingLockAction :=
  let eligible :=
    pool == kD3DPoolDefault && (usage &&& kD3DUsageDynamic) != 0 && sizeOk && ringEnabled
  if !eligible then
    .none
  else
    let isReadOnly := (sanitizedLockFlags &&& kD3DLockReadOnly) != 0
    let isNoOverwrite := !isReadOnly && (sanitizedLockFlags &&& kD3DLockNoOverwrite) != 0
    let isDiscard := !isReadOnly && !isNoOverwrite && (sanitizedLockFlags &&& kD3DLockDiscard) != 0
    if isReadOnly then
      if ringActive then .readActiveSlab else .none
    else if isNoOverwrite then
      if ringActive then .writeActiveSlabNoOverwrite else .none
    else if isDiscard then
      .rotateRetiredSlabDiscard
    else
      .rotateRetiredSlabSyncWrite

structure PeDynamicMirrorLockPlan where
  useMirror : Bool := false
  writable : Bool := false
  uploadOnUnlock : Bool := false
  fullRenameOnUnlock : Bool := false
  restrictMappedToLockRange : Bool := false
  deriving Repr, DecidableEq, BEq

def directRingOutgoingSlabStampSeq (prevLastUse curProducerSeq : Nat)
    (referencedInOpenChunk lastCommitUsedSharedRing : Bool) : Nat :=
  let needed :=
    if referencedInOpenChunk || !lastCommitUsedSharedRing then
      curProducerSeq + 1
    else
      curProducerSeq
  if prevLastUse >= needed then prevLastUse else needed

def planPeDynamicMirrorLock (alreadyMirrored : Bool) (pool usage : Nat)
    (sizeOk sharedUploadReady : Bool) (sanitizedLockFlags : Nat) : PeDynamicMirrorLockPlan :=
  let eligible :=
    pool == kD3DPoolDefault && (usage &&& kD3DUsageDynamic) != 0 && sizeOk && sharedUploadReady
  let isReadOnly := (sanitizedLockFlags &&& kD3DLockReadOnly) != 0
  let isNoOverwrite := !isReadOnly && (sanitizedLockFlags &&& kD3DLockNoOverwrite) != 0
  let isDiscard := !isReadOnly && !isNoOverwrite && (sanitizedLockFlags &&& kD3DLockDiscard) != 0
  let isSyncWrite := !isReadOnly && !isNoOverwrite && !isDiscard
  let useMirror := eligible && (alreadyMirrored || isSyncWrite)
  let writable := useMirror && !isReadOnly
  let fullRename := writable && !isNoOverwrite
  { useMirror := useMirror
  , writable := writable
  , uploadOnUnlock := writable
  , fullRenameOnUnlock := fullRename
  , restrictMappedToLockRange := writable && !fullRename }

def peStagedUploadFlushRequired (stagedRangeCount : Nat)
    (needConsumerAdvance chunkHasInStreamUploadCommit : Bool) : Bool :=
  stagedRangeCount != 0 || needConsumerAdvance || chunkHasInStreamUploadCommit

inductive ProviderBufferLockMode where
  | none
  | drawTimeUpload
  | directUmaManaged
  | managedPartialPatch
  | coreBacked
  deriving Repr, DecidableEq, BEq

inductive ProviderBufferReadSource where
  | drawTimeUpload
  | managedPartialPatch
  | directUmaManaged
  | managedGpuReadback
  | dynamicSeedAndStorage
  | coreStorageOrTempLock
  deriving Repr, DecidableEq, BEq

def planProviderBufferUnlockDrain (mode : ProviderBufferLockMode)
    (lastLockSucceeded lastLockReadOnly : Bool) (pool usage lockFlags : Nat)
    (hasBackend : Bool) : Bool :=
  match mode with
  | .drawTimeUpload | .directUmaManaged | .managedPartialPatch => false
  | .none | .coreBacked =>
    if !lastLockSucceeded then
      true
    else
      let isReadOnly := lastLockReadOnly || (lockFlags &&& kD3DLockReadOnly) != 0
      let isNoOverwrite := !isReadOnly && (lockFlags &&& kD3DLockNoOverwrite) != 0
      let isDiscard := !isReadOnly && !isNoOverwrite && (lockFlags &&& kD3DLockDiscard) != 0
      let isDynamic := (usage &&& kD3DUsageDynamic) != 0
      if isReadOnly ||
         (pool == kD3DPoolDefault && isNoOverwrite) ||
         (pool == kD3DPoolDefault && isDynamic && isDiscard && hasBackend) then
        false
      else
        true

def planProviderBufferReadSource (mode : ProviderBufferLockMode)
    (pool usage : Nat) (coreLocked hasCpuStorage : Bool) : ProviderBufferReadSource :=
  match mode with
  | .drawTimeUpload => .drawTimeUpload
  | .managedPartialPatch => .managedPartialPatch
  | .directUmaManaged => .directUmaManaged
  | .none | .coreBacked =>
    if !coreLocked && pool == kD3DPoolManaged && !hasCpuStorage then
      .managedGpuReadback
    else if !coreLocked && pool == kD3DPoolDefault && (usage &&& kD3DUsageDynamic) != 0 then
      .dynamicSeedAndStorage
    else
      .coreStorageOrTempLock

/-! ### Core Safety Theorems -/

theorem peSubresourceLock_nonIdle_rejects
    (kind : PeSubresourceKind) (curState : SubresourceLockTag)
    (hNonIdle : curState ≠ .idle)
    (hasUserMemory hasWireObject haveDesc isRtOrDs : Bool) (pool usage : Nat)
    (isFullExtent : Bool) (sanitizedFlags : Nat) (sanitizeOk defaultPoolAllowed : Bool)
    (written allowUmaFastPath writableInitialManagedLock hasPendingUmaUpload
     umaUploadCompleted : Bool) :
    let p := planPeSubresourceLock kind curState hasUserMemory hasWireObject haveDesc isRtOrDs
      pool usage isFullExtent sanitizedFlags sanitizeOk defaultPoolAllowed written allowUmaFastPath
      writableInitialManagedLock hasPendingUmaUpload umaUploadCompleted
    p.rejectInvalidCall = true ∧ p.route = .reject := by
  cases curState
  · exact absurd rfl hNonIdle
  · exact ⟨rfl, rfl⟩
  · exact ⟨rfl, rfl⟩
  · exact ⟨rfl, rfl⟩
  · exact ⟨rfl, rfl⟩

theorem peSubresourceLock_uma_requires_fresh_or_discard_and_writable
    (kind : PeSubresourceKind) (curState : SubresourceLockTag)
    (hasUserMemory hasWireObject haveDesc isRtOrDs : Bool) (pool usage : Nat)
    (isFullExtent : Bool) (sanitizedFlags : Nat) (sanitizeOk defaultPoolAllowed : Bool)
    (written allowUmaFastPath writableInitialManagedLock hasPendingUmaUpload
     umaUploadCompleted : Bool)
    (hUma : (planPeSubresourceLock kind curState hasUserMemory hasWireObject haveDesc isRtOrDs
      pool usage isFullExtent sanitizedFlags sanitizeOk defaultPoolAllowed written allowUmaFastPath
      writableInitialManagedLock hasPendingUmaUpload umaUploadCompleted).route = .tryUmaFastPath) :
    let eff := applyInitialManagedLockRule kind haveDesc written isFullExtent pool sanitizedFlags
      writableInitialManagedLock
    isFullExtent = true ∧
    (eff &&& kD3DLockReadOnly) = 0 ∧
    (written = false ∨ (eff &&& kD3DLockDiscard) ≠ 0) ∧
    isRtOrDs = false ∧
    (pool = kD3DPoolManaged ∨ (pool = kD3DPoolDefault ∧ (usage &&& kD3DUsageDynamic) ≠ 0)) := by
  cases curState <;> simp only [planPeSubresourceLock, reduceCtorEq] at hUma
  split at hUma
  · cases hUma
  · split at hUma
    · cases hUma
    · split at hUma
      · cases hUma
      · split at hUma
        · cases hUma
        · split at hUma
          · rename_i hCond
            dsimp only at hCond ⊢
            simp only [Bool.and_eq_true, Bool.not_eq_true', Bool.or_eq_true, beq_iff_eq,
              bne_iff_ne] at hCond
            refine ⟨hCond.1.1.1.2, ?_, ?_, hCond.1.1.1.1.2, ?_⟩
            · exact by simpa using hCond.1.1.2
            · rcases hCond.1.2 with hw | hd
              · exact Or.inl hw
              · exact Or.inr hd
            · exact hCond.2
          · cases hUma

theorem peSubresourceUnlock_dcActive_rejects
    (kind : PeSubresourceKind) (hasUserMemory isLevel0 : Bool) (lockFlags pool : Nat)
    (useSurfaceHazardFlush : Bool) :
    (planPeSubresourceUnlock kind .dcActive hasUserMemory isLevel0 lockFlags pool
      useSurfaceHazardFlush).route = .rejectInvalidCall := rfl

theorem peSubresourceUnlock_readonly_never_marks_autogen_dirty
    (kind : PeSubresourceKind) (curState : SubresourceLockTag)
    (hasUserMemory isLevel0 : Bool) (lockFlags pool : Nat)
    (useSurfaceHazardFlush : Bool)
    (hRo : (lockFlags &&& kD3DLockReadOnly) ≠ 0) :
    (planPeSubresourceUnlock kind curState hasUserMemory isLevel0 lockFlags pool
      useSurfaceHazardFlush).markAutogenDirty = false := by
  have hEqF : ((lockFlags &&& kD3DLockReadOnly) == 0) = false := beq_false_of_ne hRo
  cases curState
  · cases hasUserMemory <;> cases kind <;> rfl
  · simp [planPeSubresourceUnlock, hEqF]
  · simp [planPeSubresourceUnlock, hEqF]
  · simp [planPeSubresourceUnlock, hEqF]
  · rfl

theorem peSubresourceUnlock_umaCommit_only_from_umaLocked
    (kind : PeSubresourceKind) (curState : SubresourceLockTag)
    (hasUserMemory isLevel0 : Bool) (lockFlags pool : Nat)
    (useSurfaceHazardFlush : Bool) :
    (planPeSubresourceUnlock kind curState hasUserMemory isLevel0 lockFlags pool
      useSurfaceHazardFlush).route = .umaCommit ↔ curState = .umaLocked := by
  cases curState
  · constructor
    · intro h
      cases hasUserMemory <;> cases kind <;> cases h
    · intro h; cases h
  · simp [planPeSubresourceUnlock]
  · simp [planPeSubresourceUnlock]
  · simp [planPeSubresourceUnlock]
  · simp [planPeSubresourceUnlock]

theorem peSubresourceUnlock_texture2D_accepts_redundant
    (isLevel0 : Bool) (lockFlags pool : Nat) (useSurfaceHazardFlush : Bool) :
    (planPeSubresourceUnlock .texture2D .idle false isLevel0 lockFlags pool
      useSurfaceHazardFlush).acceptRedundantBridgeInvalidCallAsOk = true ∧
    (planPeSubresourceUnlock .texture2D .bridgeLocked false isLevel0 lockFlags pool
      useSurfaceHazardFlush).acceptRedundantBridgeInvalidCallAsOk = true ∧
    (planPeSubresourceUnlock .cubeFace .idle false isLevel0 lockFlags pool
      useSurfaceHazardFlush).acceptRedundantBridgeInvalidCallAsOk = false :=
  ⟨rfl, rfl, rfl⟩

theorem providerBufferUnlockDrain_uma_and_dtu_never_drain
    (lastLockSucceeded lastLockReadOnly : Bool) (pool usage lockFlags : Nat)
    (hasBackend : Bool) :
    planProviderBufferUnlockDrain .drawTimeUpload lastLockSucceeded lastLockReadOnly
      pool usage lockFlags hasBackend = false ∧
    planProviderBufferUnlockDrain .directUmaManaged lastLockSucceeded lastLockReadOnly
      pool usage lockFlags hasBackend = false ∧
    planProviderBufferUnlockDrain .managedPartialPatch lastLockSucceeded lastLockReadOnly
      pool usage lockFlags hasBackend = false :=
  ⟨rfl, rfl, rfl⟩

theorem subresourceDecode_cube_mip_in_bounds (level levels : Nat) (hPos : levels > 0) :
    subresourceMipForLevel true level levels < levels := by
  unfold subresourceMipForLevel
  simp [hPos, Nat.mod_lt _ hPos]

theorem peDynamicMirrorLock_preserves_fast_paths_when_not_mirrored
    (pool usage : Nat) (sizeOk sharedUploadReady : Bool) (sanitizedLockFlags : Nat)
    (hFast : (sanitizedLockFlags &&& kD3DLockReadOnly) ≠ 0 ∨
             (sanitizedLockFlags &&& kD3DLockNoOverwrite) ≠ 0 ∨
             (sanitizedLockFlags &&& kD3DLockDiscard) ≠ 0) :
    (planPeDynamicMirrorLock false pool usage sizeOk sharedUploadReady
      sanitizedLockFlags).useMirror = false := by
  unfold planPeDynamicMirrorLock
  rcases hFast with hRo | hNo | hDis
  · have hRoT : ((sanitizedLockFlags &&& kD3DLockReadOnly) != 0) = true := bne_iff_ne.mpr hRo
    simp [hRoT]
  · have hNoT : ((sanitizedLockFlags &&& kD3DLockNoOverwrite) != 0) = true := bne_iff_ne.mpr hNo
    by_cases hRo : (sanitizedLockFlags &&& kD3DLockReadOnly) = 0
    · simp [hRo, hNoT]
    · have hRoT : ((sanitizedLockFlags &&& kD3DLockReadOnly) != 0) = true := bne_iff_ne.mpr hRo
      simp [hRoT]
  · have hDisT : ((sanitizedLockFlags &&& kD3DLockDiscard) != 0) = true := bne_iff_ne.mpr hDis
    by_cases hRo : (sanitizedLockFlags &&& kD3DLockReadOnly) = 0
    · by_cases hNo : (sanitizedLockFlags &&& kD3DLockNoOverwrite) = 0
      · simp [hRo, hNo, hDisT]
      · have hNoT : ((sanitizedLockFlags &&& kD3DLockNoOverwrite) != 0) = true := bne_iff_ne.mpr hNo
        simp [hRo, hNoT]
    · have hRoT : ((sanitizedLockFlags &&& kD3DLockReadOnly) != 0) = true := bne_iff_ne.mpr hRo
      simp [hRoT]

theorem peDynamicMirrorLock_syncWrite_uses_full_rename
    (alreadyMirrored : Bool) (usage : Nat) (sanitizedLockFlags : Nat)
    (hDyn : (usage &&& kD3DUsageDynamic) ≠ 0)
    (hNotRo : (sanitizedLockFlags &&& kD3DLockReadOnly) = 0)
    (hNotNo : (sanitizedLockFlags &&& kD3DLockNoOverwrite) = 0)
    (hNotDis : (sanitizedLockFlags &&& kD3DLockDiscard) = 0) :
    let p := planPeDynamicMirrorLock alreadyMirrored kD3DPoolDefault usage true true
      sanitizedLockFlags
    p.useMirror = true ∧ p.writable = true ∧
    p.uploadOnUnlock = true ∧ p.fullRenameOnUnlock = true := by
  have hDynT : ((usage &&& kD3DUsageDynamic) != 0) = true := bne_iff_ne.mpr hDyn
  simp [planPeDynamicMirrorLock, hDynT, hNotRo, hNotNo, hNotDis]

theorem peDynamicMirrorLock_readonly_never_uploads
    (alreadyMirrored : Bool) (pool usage : Nat) (sizeOk sharedUploadReady : Bool)
    (sanitizedLockFlags : Nat)
    (hRo : (sanitizedLockFlags &&& kD3DLockReadOnly) ≠ 0) :
    let p := planPeDynamicMirrorLock alreadyMirrored pool usage sizeOk sharedUploadReady
      sanitizedLockFlags
    p.writable = false ∧ p.uploadOnUnlock = false ∧ p.fullRenameOnUnlock = false := by
  have hRoT : ((sanitizedLockFlags &&& kD3DLockReadOnly) != 0) = true := bne_iff_ne.mpr hRo
  simp [planPeDynamicMirrorLock, hRoT]

/-! ### Independent Byte-Level Dynamic Buffer Semantics & Refinement Proofs -/

def inRange (off size addr : Nat) : Bool :=
  decide (off ≤ addr ∧ addr < off + size)

structure D3d9DynamicBufferSem where
  bufSize : Nat
  bytes : Nat → Nat
  written : Nat → Bool

def semApplyDiscard (sem : D3d9DynamicBufferSem) (off size : Nat)
    (patch : Nat → Nat) : D3d9DynamicBufferSem :=
  { bufSize := sem.bufSize
  , bytes := fun a => if inRange off size a then patch a else 0
  , written := fun a => inRange off size a }

def semApplyPreservingWrite (sem : D3d9DynamicBufferSem) (off size : Nat)
    (patch : Nat → Nat) (touched : Nat → Bool) : D3d9DynamicBufferSem :=
  { bufSize := sem.bufSize
  , bytes := fun a => if inRange off size a && touched a then patch a else sem.bytes a
  , written := fun a => sem.written a || (inRange off size a && touched a) }

def copyPrefix (src dst : Nat → Nat) (prefixLen : Nat) : Nat → Nat :=
  fun a => if a < prefixLen then src a else dst a

def applyPartialWrite (mem patch : Nat → Nat) (off size : Nat)
    (touched : Nat → Bool) : Nat → Nat :=
  fun a => if inRange off size a && touched a then patch a else mem a

private theorem clampedRangeEnd_le_bufSize (off size bufSize : Nat) :
    clampedRangeEnd off size bufSize ≤ bufSize := by
  unfold clampedRangeEnd
  split
  · exact Nat.le_refl _
  · split <;> omega

private theorem clampedRangeEnd_eq_add (off size bufSize : Nat)
    (hOff : off ≤ bufSize) (hSize : size ≤ bufSize - off) :
    clampedRangeEnd off size bufSize = off + size := by
  unfold clampedRangeEnd
  split
  · omega
  · split <;> omega

theorem advancePeBufferValidEnd_le_bufSize
    (prevValidEnd off size bufSize : Nat) (isDiscard : Bool) :
    advancePeBufferValidEnd prevValidEnd off size bufSize isDiscard ≤ bufSize := by
  have hLock := clampedRangeEnd_le_bufSize off size bufSize
  unfold advancePeBufferValidEnd
  cases isDiscard <;> dsimp only
  · simp only [Bool.false_eq_true, ite_false]
    split
    · split <;> omega
    · exact hLock
  · simp only [ite_true]
    exact hLock

theorem advancePeBufferValidEnd_covers_discard
    (sem : D3d9DynamicBufferSem) (prevValidEnd off size : Nat) (patch : Nat → Nat)
    (hOff : off ≤ sem.bufSize) (hSize : size ≤ sem.bufSize - off) :
    ∀ a, a < sem.bufSize →
      (semApplyDiscard sem off size patch).written a = true →
      a < advancePeBufferValidEnd prevValidEnd off size sem.bufSize true := by
  intro a _hLt hW
  have hAdd := clampedRangeEnd_eq_add off size sem.bufSize hOff hSize
  simp only [semApplyDiscard, inRange, decide_eq_true_eq] at hW
  simp only [advancePeBufferValidEnd, ite_true, hAdd]
  exact hW.2

theorem advancePeBufferValidEnd_covers_preserving_write
    (sem : D3d9DynamicBufferSem) (prevValidEnd off size : Nat)
    (patch : Nat → Nat) (touched : Nat → Bool)
    (hPrev : ∀ a, a < sem.bufSize → sem.written a = true → a < prevValidEnd)
    (hPrevLe : prevValidEnd ≤ sem.bufSize)
    (hOff : off ≤ sem.bufSize) (hSize : size ≤ sem.bufSize - off) :
    ∀ a, a < sem.bufSize →
      (semApplyPreservingWrite sem off size patch touched).written a = true →
      a < advancePeBufferValidEnd prevValidEnd off size sem.bufSize false := by
  intro a hLt hW
  have hAdd := clampedRangeEnd_eq_add off size sem.bufSize hOff hSize
  simp only [semApplyPreservingWrite, Bool.or_eq_true, Bool.and_eq_true,
    inRange, decide_eq_true_eq] at hW
  simp only [advancePeBufferValidEnd, Bool.false_eq_true, ite_false, hAdd]
  split
  · rcases hW with hOld | ⟨⟨_, hIn⟩, _⟩
    · exact hPrev a hLt hOld
    · omega
  · rcases hW with hOld | ⟨⟨_, hIn⟩, _⟩
    · have := hPrev a hLt hOld
      omega
    · exact hIn

theorem directRing_syncWrite_refines_d3d9_and_noninterfering
    (sem : D3d9DynamicBufferSem) (src oldDst patch : Nat → Nat) (touched : Nat → Bool)
    (prevValidEnd off size activeSlab dstSlab completedSeq : Nat) (direct : Bool)
    (lastUse : Nat → Nat)
    (hAuth : ∀ a, a < sem.bufSize → sem.written a = true → src a = sem.bytes a)
    (hValid : ∀ a, a < sem.bufSize → sem.written a = true → a < prevValidEnd)
    (hRet : Dxmt9Rings.RenameRing.isDirectRingRetiredSlab activeSlab dstSlab direct
      (lastUse dstSlab) completedSeq = true) :
    let dstAfter := applyPartialWrite (copyPrefix src oldDst prevValidEnd) patch off size touched
    let sem' := semApplyPreservingWrite sem off size patch touched
    (∀ a, a < sem.bufSize → sem'.written a = true → dstAfter a = sem'.bytes a) ∧
    (lastUse dstSlab ≤ completedSeq ∧ (direct = true → dstSlab ≠ activeSlab)) := by
  refine ⟨?_, Dxmt9Rings.RenameRing.isDirectRingRetiredSlab_safe activeSlab dstSlab direct
    (lastUse dstSlab) completedSeq hRet⟩
  intro a hLt hW
  dsimp only [applyPartialWrite, copyPrefix, semApplyPreservingWrite] at hW ⊢
  by_cases hTouch : (inRange off size a && touched a) = true
  · simp [hTouch]
  · simp only [Bool.not_eq_true] at hTouch
    rw [hTouch, Bool.or_false] at hW
    have hPre : a < prevValidEnd := hValid a hLt hW
    simp [hTouch, hPre, hAuth a hLt hW]

theorem directRing_exit_stamp_and_return_safe
    (activeSlab j curSeq completedSeq completedSeq' lastUseJ : Nat)
    (hCur : completedSeq ≤ curSeq)
    (hRetJ : lastUseJ ≤ completedSeq') :
    Dxmt9Rings.RenameRing.isDirectRingRetiredSlab activeSlab activeSlab false
      (curSeq + 1) completedSeq = false ∧
    Dxmt9Rings.RenameRing.isDirectRingRetiredSlab activeSlab j false
      lastUseJ completedSeq' = true := by
  unfold Dxmt9Rings.RenameRing.isDirectRingRetiredSlab
  constructor
  · have hGt : ¬(curSeq + 1 ≤ completedSeq) := by omega
    simp [hGt]
  · simp [hRetJ]

theorem directRingOutgoingSlabStampSeq_monotone
    (prevLastUse curSeq : Nat) (refInOpen lastShared : Bool) :
    prevLastUse ≤ directRingOutgoingSlabStampSeq prevLastUse curSeq refInOpen lastShared := by
  unfold directRingOutgoingSlabStampSeq
  cases refInOpen <;> cases lastShared <;>
    simp only [Bool.not_true, Bool.not_false, Bool.or_true, Bool.or_false,
      Bool.false_eq_true, ↓reduceIte] <;> split <;> omega

theorem directRingOutgoingSlabStampSeq_covers_live_use
    (prevLastUse curSeq : Nat) (refInOpen lastShared : Bool) :
    ((refInOpen = true ∨ lastShared = false) →
      curSeq + 1 ≤ directRingOutgoingSlabStampSeq prevLastUse curSeq refInOpen lastShared) ∧
    (refInOpen = false → lastShared = true →
      curSeq ≤ directRingOutgoingSlabStampSeq prevLastUse curSeq refInOpen lastShared) := by
  unfold directRingOutgoingSlabStampSeq
  cases refInOpen <;> cases lastShared <;>
    simp only [Bool.not_true, Bool.not_false, Bool.or_true, Bool.or_false,
      Bool.false_eq_true, ↓reduceIte]
  · exact ⟨fun _ => by split <;> omega, fun _ h => by contradiction⟩
  · exact ⟨fun h => by rcases h with h1 | h2 <;> contradiction,
           fun _ _ => by split <;> omega⟩
  · exact ⟨fun _ => by split <;> omega, fun h _ => by contradiction⟩
  · exact ⟨fun _ => by split <;> omega, fun h _ => by contradiction⟩

theorem directRingOutgoingSlabStampSeq_exact_unreferenced
    (prevLastUse curSeq : Nat) (hPrev : prevLastUse ≤ curSeq) :
    directRingOutgoingSlabStampSeq prevLastUse curSeq false true = curSeq := by
  unfold directRingOutgoingSlabStampSeq
  dsimp only
  simp only [Bool.not_true, Bool.or_self, Bool.false_eq_true, ↓reduceIte]
  split <;> omega

theorem directRingOutgoingSlabStampSeq_blocks_inflight_open_or_legacy
    (activeSlab prevLastUse curSeq completedSeq : Nat)
    (refInOpen lastShared : Bool)
    (hLive : refInOpen = true ∨ lastShared = false)
    (hCur : completedSeq ≤ curSeq) :
    Dxmt9Rings.RenameRing.isDirectRingRetiredSlab activeSlab activeSlab false
      (directRingOutgoingSlabStampSeq prevLastUse curSeq refInOpen lastShared)
      completedSeq = false := by
  have hBound := (directRingOutgoingSlabStampSeq_covers_live_use prevLastUse curSeq
    refInOpen lastShared).1 hLive
  unfold Dxmt9Rings.RenameRing.isDirectRingRetiredSlab
  have hGt : ¬(directRingOutgoingSlabStampSeq prevLastUse curSeq refInOpen lastShared ≤
      completedSeq) := by omega
  simp [hGt]

theorem peDirectRingLock_allows_return_when_inactive
    (usage sanitizedLockFlags : Nat) (hDyn : (usage &&& kD3DUsageDynamic) ≠ 0) :
    let act := planPeDirectRingLock kD3DPoolDefault usage true true false sanitizedLockFlags
    let isRo := (sanitizedLockFlags &&& kD3DLockReadOnly) != 0
    let isNo := !isRo && (sanitizedLockFlags &&& kD3DLockNoOverwrite) != 0
    let isDis := !isRo && !isNo && (sanitizedLockFlags &&& kD3DLockDiscard) != 0
    (isRo = true → act = .none) ∧
    (isNo = true → act = .none) ∧
    (isDis = true → act = .rotateRetiredSlabDiscard) ∧
    (isRo = false → isNo = false → isDis = false → act = .rotateRetiredSlabSyncWrite) := by
  have hDynT : ((usage &&& kD3DUsageDynamic) != 0) = true := bne_iff_ne.mpr hDyn
  unfold planPeDirectRingLock
  dsimp only
  simp only [kD3DPoolDefault, beq_self_eq_true, hDynT, Bool.and_self, Bool.not_true,
    Bool.false_eq_true, ite_false]
  by_cases hRo : ((sanitizedLockFlags &&& kD3DLockReadOnly) != 0) = true
  · simp [hRo]
  · by_cases hNo : ((sanitizedLockFlags &&& kD3DLockNoOverwrite) != 0) = true
    · simp [hRo, hNo]
    · by_cases hDis : ((sanitizedLockFlags &&& kD3DLockDiscard) != 0) = true
      · simp [hRo, hNo, hDis]
      · simp [hRo, hNo, hDis]

theorem peDynamicMirrorLock_restricts_mapped_on_partial_upload
    (alreadyMirrored : Bool) (pool usage : Nat) (sizeOk sharedUploadReady : Bool)
    (sanitizedLockFlags : Nat)
    (hWritable : (planPeDynamicMirrorLock alreadyMirrored pool usage sizeOk sharedUploadReady
      sanitizedLockFlags).writable = true)
    (hNotFull : (planPeDynamicMirrorLock alreadyMirrored pool usage sizeOk sharedUploadReady
      sanitizedLockFlags).fullRenameOnUnlock = false) :
    (planPeDynamicMirrorLock alreadyMirrored pool usage sizeOk sharedUploadReady
      sanitizedLockFlags).restrictMappedToLockRange = true := by
  dsimp only [planPeDynamicMirrorLock] at hWritable hNotFull ⊢
  rw [hWritable, Bool.true_and] at hNotFull ⊢
  rw [hNotFull]
  rfl

theorem peStagedUploadFlushRequired_covers_chunk_commit :
    peStagedUploadFlushRequired 0 false true = true := by
  decide

def kPeStagedUploadU32Max : Nat := 4294967295
def kPeStagedUploadAlign : Nat := 16

/-- Checked 16-byte alignment and half-ring capacity guard for PE staged
shared-upload-ring allocations. Returns `0` when `size == 0`, 16-byte rounding
would overflow `uint32_t`, or the aligned size is not strictly less than
`ringCapacity / 2`. -/
def peStagedUploadAllocBytes (size ringCapacity : Nat) : Nat :=
  if size == 0 || size > 4294967280 then
    0
  else
    let aligned := ((size + 15) / 16) * 16
    if aligned < ringCapacity / 2 then aligned else 0

/-- Overflow-safe slice bounds check `srcOffset + size <= boundCapacity`. -/
def peUploadSliceInBounds (srcOffset size boundCapacity : Nat) : Bool :=
  srcOffset <= boundCapacity && size <= boundCapacity - srcOffset

theorem peStagedUploadAllocBytes_zero_and_overflow_rejected
    (size ringCapacity : Nat) :
    peStagedUploadAllocBytes 0 ringCapacity = 0 ∧
    (size > kPeStagedUploadU32Max - 15 → peStagedUploadAllocBytes size ringCapacity = 0) := by
  constructor
  · simp [peStagedUploadAllocBytes]
  · intro hGt
    unfold kPeStagedUploadU32Max at hGt
    unfold peStagedUploadAllocBytes
    have hCond : (size == 0 || decide (size > 4294967280)) = true := by
      simp only [Bool.or_eq_true, decide_eq_true_eq]
      right
      omega
    simp [hCond]

theorem peStagedUploadAllocBytes_sound
    {size ringCapacity r : Nat}
    (h : peStagedUploadAllocBytes size ringCapacity = r)
    (hne : r ≠ 0) :
    0 < size ∧ size ≤ r ∧ r < size + 16 ∧ r % 16 = 0 ∧
    r ≤ kPeStagedUploadU32Max ∧ r < ringCapacity / 2 := by
  unfold peStagedUploadAllocBytes at h
  unfold kPeStagedUploadU32Max
  split at h
  · exact absurd h.symm hne
  · rename_i hNotBad
    simp only [Bool.or_eq_true, beq_iff_eq, decide_eq_true_eq, not_or] at hNotBad
    dsimp only at h
    split at h
    · rename_i hLtCap
      subst h
      have hDiv := Nat.div_add_mod (size + 15) 16
      have hMod : (size + 15) % 16 < 16 := Nat.mod_lt _ (by decide)
      omega
    · exact absurd h.symm hne

theorem peStagedUploadAllocBytes_minimal
    {size ringCapacity r : Nat}
    (h : peStagedUploadAllocBytes size ringCapacity = r)
    (hne : r ≠ 0)
    (m : Nat) (hge : size ≤ m) (hmod : m % 16 = 0) :
    r ≤ m := by
  unfold peStagedUploadAllocBytes at h
  split at h
  · exact absurd h.symm hne
  · dsimp only at h
    split at h
    · subst h
      have hDivS := Nat.div_add_mod (size + 15) 16
      have hModS : (size + 15) % 16 < 16 := Nat.mod_lt _ (by decide)
      have hDivM := Nat.div_add_mod m 16
      omega
    · exact absurd h.symm hne

theorem peUploadSliceInBounds_iff
    (srcOffset size boundCapacity : Nat) :
    peUploadSliceInBounds srcOffset size boundCapacity = true ↔
    srcOffset + size ≤ boundCapacity := by
  unfold peUploadSliceInBounds
  simp only [Bool.and_eq_true, decide_eq_true_eq]
  omega

/-! ### Pilot 2: Pure `PeDirectRingSlabLease` FSM (`R-VERIF-22.6`, `R-VERIF-22.7`) -/

structure PeDirectRingLeaseState where
  probed : Bool := false
  enabled : Bool := false
  active : Bool := false
  priorWritableLocks : Nat := 0
  slabCount : Nat := 0
  slabSize : Nat := 0
  activeSlab : Nat := 0
  activeSlabSwitchSeq : Nat := 0
  deriving Repr, DecidableEq, BEq

inductive PeDirectRingLeaseEventTag where
  | markProbed
  | noteWritableLock
  | configure
  | stampOutgoing
  | commitSlabSwitch
  | exitToFallback
  deriving Repr, DecidableEq, BEq

structure PeDirectRingLeaseEvent where
  tag : PeDirectRingLeaseEventTag := .markProbed
  slabCount : Nat := 0
  slabSize : Nat := 0
  requestedActiveSlab : Nat := 0
  minSize : Nat := 0
  slabsValid : Bool := false
  prevSlotSeq : Nat := 0
  producerSeq : Nat := 0
  openChunkReferencesBuffer : Bool := false
  lastCommitUsedSharedRing : Bool := false
  newSlab : Nat := 0
  switchChunkSeq : Nat := 0
  stampedOutgoing : Bool := false
  deriving Repr, DecidableEq, BEq

inductive PeDirectRingLeaseEffectTag where
  | none
  | rejectConfigure
  | applyConfigure
  | stampRejected
  | writeSlabStamp
  | rejectSlabSwitch
  | rejectInvalidEvent
  deriving Repr, DecidableEq, BEq

def PeDirectRingLeaseEffectTag.toNat : PeDirectRingLeaseEffectTag → Nat
  | .none => 0
  | .rejectConfigure => 1
  | .applyConfigure => 2
  | .stampRejected => 3
  | .writeSlabStamp => 4
  | .rejectSlabSwitch => 5
  | .rejectInvalidEvent => 6

def PeDirectRingLeaseState.wf (st : PeDirectRingLeaseState) : Prop :=
  (st.active = true → st.enabled = true) ∧
  (st.enabled = true →
    2 ≤ st.slabCount ∧
    st.slabCount ≤ Dxmt9Rings.RenameRing.kDirectRingMaxSlabs ∧
    st.activeSlab < st.slabCount)

structure PeDirectRingLeaseEffect where
  tag : PeDirectRingLeaseEffectTag := .none
  slabIndex : Nat := 0
  stampSeq : Nat := 0
  deriving Repr, DecidableEq, BEq

structure PeDirectRingLeaseStepResult where
  next : PeDirectRingLeaseState := {}
  effect : PeDirectRingLeaseEffect := {}
  deriving Repr, DecidableEq, BEq

def stepPeDirectRingLease (st : PeDirectRingLeaseState) (ev : PeDirectRingLeaseEvent) :
    PeDirectRingLeaseStepResult :=
  match ev.tag with
  | .markProbed =>
    { next := { st with probed := true }, effect := { tag := .none, slabIndex := 0, stampSeq := 0 } }
  | .noteWritableLock =>
    let nextWrites :=
      if st.priorWritableLocks < kPeDirectRingWarmupWrites then
        st.priorWritableLocks + 1
      else
        st.priorWritableLocks
    { next := { st with priorWritableLocks := nextWrites }
    , effect := { tag := .none, slabIndex := 0, stampSeq := 0 } }
  | .configure =>
    if st.enabled || ev.slabSize < ev.minSize || !ev.slabsValid ||
       ev.slabCount < 2 || ev.slabCount > Dxmt9Rings.RenameRing.kDirectRingMaxSlabs then
      { next := st, effect := { tag := .rejectConfigure, slabIndex := 0, stampSeq := 0 } }
    else
      let clampedActive := if ev.requestedActiveSlab < ev.slabCount then ev.requestedActiveSlab else 0
      { next := { st with
          enabled := true
          active := true
          slabCount := ev.slabCount
          slabSize := ev.slabSize
          activeSlab := clampedActive
          activeSlabSwitchSeq := 0 }
      , effect := { tag := .applyConfigure, slabIndex := clampedActive, stampSeq := 0 } }
  | .stampOutgoing =>
    if !st.active || st.activeSlab >= st.slabCount then
      { next := st, effect := { tag := .stampRejected, slabIndex := 0, stampSeq := 0 } }
    else
      let pendingInOpenChunk :=
        ev.openChunkReferencesBuffer || st.activeSlabSwitchSeq > ev.producerSeq
      let stamped :=
        directRingOutgoingSlabStampSeq ev.prevSlotSeq ev.producerSeq pendingInOpenChunk
          ev.lastCommitUsedSharedRing
      { next := st, effect := { tag := .writeSlabStamp, slabIndex := st.activeSlab, stampSeq := stamped } }
  | .commitSlabSwitch =>
    if !st.enabled || ev.newSlab >= st.slabCount then
      { next := st, effect := { tag := .rejectSlabSwitch, slabIndex := 0, stampSeq := 0 } }
    else
      { next := { st with
          activeSlab := ev.newSlab
          activeSlabSwitchSeq := ev.switchChunkSeq
          active := true }
      , effect := { tag := .none, slabIndex := 0, stampSeq := 0 } }
  | .exitToFallback =>
    let nextEnabled := if st.active && !ev.stampedOutgoing then false else st.enabled
    { next := { st with enabled := nextEnabled, active := false }
    , effect := { tag := .none, slabIndex := 0, stampSeq := 0 } }

theorem stepPeDirectRingLease_init_wf :
    PeDirectRingLeaseState.wf {} := by
  refine ⟨(fun h => by cases h), (fun h => by cases h)⟩

theorem stepPeDirectRingLease_configure_bounds
    (st : PeDirectRingLeaseState) (ev : PeDirectRingLeaseEvent)
    (hTag : ev.tag = .configure)
    (hOk : (stepPeDirectRingLease st ev).effect.tag = .applyConfigure) :
    let st' := (stepPeDirectRingLease st ev).next
    st.enabled = false ∧
    st'.enabled = true ∧ st'.active = true ∧
    2 ≤ st'.slabCount ∧ st'.slabCount ≤ Dxmt9Rings.RenameRing.kDirectRingMaxSlabs ∧
    st'.activeSlab < st'.slabCount ∧ ev.minSize ≤ st'.slabSize := by
  unfold stepPeDirectRingLease at hOk ⊢
  rw [hTag] at hOk ⊢
  dsimp only at hOk ⊢
  split at hOk
  · cases hOk
  · rename_i hValid
    have hCond : (st.enabled || ev.slabSize < ev.minSize || !ev.slabsValid ||
        ev.slabCount < 2 || ev.slabCount > Dxmt9Rings.RenameRing.kDirectRingMaxSlabs) = false := by
      cases hv : (st.enabled || ev.slabSize < ev.minSize || !ev.slabsValid ||
          ev.slabCount < 2 || ev.slabCount > Dxmt9Rings.RenameRing.kDirectRingMaxSlabs)
      · rfl
      · exact absurd hv hValid
    simp only [hCond, Bool.false_eq_true, ↓reduceIte]
    simp only [Bool.or_eq_true, Bool.not_eq_true', decide_eq_true_eq, not_or] at hValid
    have hNotEn : st.enabled = false := by
      cases he : st.enabled
      · rfl
      · exact absurd he hValid.1.1.1.1
    refine ⟨hNotEn, trivial, trivial, by omega, by omega, ?_, by omega⟩
    split <;> omega

theorem stepPeDirectRingLease_commitSlabSwitch_disabled_rejected
    (st : PeDirectRingLeaseState) (ev : PeDirectRingLeaseEvent)
    (hTag : ev.tag = .commitSlabSwitch)
    (hDis : st.enabled = false) :
    stepPeDirectRingLease st ev =
      { next := st, effect := { tag := .rejectSlabSwitch, slabIndex := 0, stampSeq := 0 } } := by
  unfold stepPeDirectRingLease
  rw [hTag, hDis]
  simp

theorem stepPeDirectRingLease_commitSlabSwitch_oob_rejected
    (st : PeDirectRingLeaseState) (ev : PeDirectRingLeaseEvent)
    (hTag : ev.tag = .commitSlabSwitch)
    (hOob : ev.newSlab ≥ st.slabCount) :
    stepPeDirectRingLease st ev =
      { next := st, effect := { tag := .rejectSlabSwitch, slabIndex := 0, stampSeq := 0 } } := by
  unfold stepPeDirectRingLease
  rw [hTag]
  simp [hOob]

theorem stepPeDirectRingLease_preserves_wf
    (st : PeDirectRingLeaseState) (ev : PeDirectRingLeaseEvent)
    (hWf : st.wf) :
    (stepPeDirectRingLease st ev).next.wf := by
  unfold stepPeDirectRingLease
  cases ev.tag with
  | markProbed => exact hWf
  | noteWritableLock => exact hWf
  | configure =>
    dsimp only
    split
    · exact hWf
    · rename_i hValid
      simp only [Bool.or_eq_true, Bool.not_eq_true', decide_eq_true_eq, not_or] at hValid
      dsimp only [PeDirectRingLeaseState.wf]
      refine ⟨(fun _ => rfl), (fun _ => ⟨by omega, by omega, ?_⟩)⟩
      split <;> omega
  | stampOutgoing =>
    dsimp only
    split <;> exact hWf
  | commitSlabSwitch =>
    dsimp only
    split
    · exact hWf
    · rename_i hValid
      simp only [Bool.or_eq_true, Bool.not_eq_true', decide_eq_true_eq, not_or] at hValid
      have hEn : st.enabled = true := by
        cases he : st.enabled
        · exact absurd he hValid.1
        · rfl
      have hB := hWf.2 hEn
      dsimp only [PeDirectRingLeaseState.wf]
      refine ⟨(fun _ => hEn), (fun _ => ⟨hB.1, hB.2.1, by omega⟩)⟩
  | exitToFallback =>
    dsimp only [PeDirectRingLeaseState.wf]
    refine ⟨(fun h => by cases h), (fun hEn => ?_)⟩
    by_cases hOld : st.enabled = true
    · exact hWf.2 hOld
    · split at hEn
      · cases hEn
      · exact absurd hEn hOld

theorem stepPeDirectRingLease_stamp_requires_active_and_covers_uncommitted_switch
    (st : PeDirectRingLeaseState) (ev : PeDirectRingLeaseEvent)
    (hTag : ev.tag = .stampOutgoing)
    (hOk : (stepPeDirectRingLease st ev).effect.tag = .writeSlabStamp) :
    st.active = true ∧ st.activeSlab < st.slabCount ∧
    (stepPeDirectRingLease st ev).effect.slabIndex = st.activeSlab ∧
    (st.activeSlabSwitchSeq > ev.producerSeq →
      ev.producerSeq + 1 ≤ (stepPeDirectRingLease st ev).effect.stampSeq) := by
  unfold stepPeDirectRingLease at hOk ⊢
  rw [hTag] at hOk ⊢
  dsimp only at hOk ⊢
  split at hOk
  · cases hOk
  · rename_i hValid
    have hCond : (!st.active || st.activeSlab >= st.slabCount) = false := by
      cases hv : (!st.active || st.activeSlab >= st.slabCount)
      · rfl
      · exact absurd hv hValid
    simp only [hCond, Bool.false_eq_true, ↓reduceIte]
    simp only [Bool.or_eq_true, Bool.not_eq_true', decide_eq_true_eq, not_or] at hValid
    have hAct : st.active = true := by
      cases ha : st.active
      · exact absurd ha hValid.1
      · rfl
    refine ⟨hAct, by omega, trivial, fun hUncommitted => ?_⟩
    have hPending : (ev.openChunkReferencesBuffer || decide (st.activeSlabSwitchSeq > ev.producerSeq)) = true := by
      simp [hUncommitted]
    exact (directRingOutgoingSlabStampSeq_covers_live_use ev.prevSlotSeq ev.producerSeq
      (ev.openChunkReferencesBuffer || decide (st.activeSlabSwitchSeq > ev.producerSeq))
      ev.lastCommitUsedSharedRing).1 (Or.inl hPending)

theorem stepPeDirectRingLease_exit_unstamped_active_clears_enabled
    (st : PeDirectRingLeaseState) (ev : PeDirectRingLeaseEvent)
    (hTag : ev.tag = .exitToFallback) :
    (stepPeDirectRingLease st ev).next.active = false ∧
    (st.active = true → ev.stampedOutgoing = false →
      (stepPeDirectRingLease st ev).next.enabled = false) ∧
    (st.active = false →
      (stepPeDirectRingLease st ev).next.enabled = st.enabled) := by
  unfold stepPeDirectRingLease
  rw [hTag]
  dsimp only
  refine ⟨rfl, ?_, ?_⟩
  · intro ha hs
    simp [ha, hs]
  · intro ha
    simp [ha]

theorem stepPeDirectRingLease_noteWritableLock_bounded
    (st : PeDirectRingLeaseState) (ev : PeDirectRingLeaseEvent)
    (hTag : ev.tag = .noteWritableLock)
    (hBound : st.priorWritableLocks ≤ kPeDirectRingWarmupWrites) :
    (stepPeDirectRingLease st ev).next.priorWritableLocks ≤ kPeDirectRingWarmupWrites := by
  unfold stepPeDirectRingLease
  rw [hTag]
  dsimp only
  split <;> omega

end Dxmt9Semantics.SubresourceLockFsm
