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
      | .texture2D | .cubeFace =>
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
      | .texture2DSurface => true
      | .texture2D | .cubeFace | .cubeSurface | .standaloneSurface => false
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

structure PeDynamicMirrorLockPlan where
  useMirror : Bool := false
  writable : Bool := false
  uploadOnUnlock : Bool := false
  fullRenameOnUnlock : Bool := false
  deriving Repr, DecidableEq, BEq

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
  { useMirror := useMirror
  , writable := writable
  , uploadOnUnlock := writable
  , fullRenameOnUnlock := writable && !isNoOverwrite }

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

end Dxmt9Semantics.SubresourceLockFsm
