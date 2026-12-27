/-!
# WSI Adapter Selection Priority & Surface/Layer Lifecycle FSM (`F-WSI-1.1`–`1.2`)

Formal-First models and proofs for:
- `F-WSI-1.1`: Deterministic WSI adapter selection total function
  `selectWsiAdapter(caps, headless)` over
  `{WineSurfaceUnixCall, OwnedLayer, ExtEscape, LegacyMacdrv, Headless, Unavailable}`,
  proving priority ordering, fail-closed `Unavailable`, and orthogonality from
  unixlib loader capability.
- `F-WSI-1.2`: Closed 6-state surface/layer lifecycle FSM
  (`Unbound`, `Acquiring`, `Active`, `Rebinding`, `Quiescing`, `Released`) proving:
  1. Acquisition failure rolls back cleanly to `Unbound` with zero leaked tokens.
  2. Reset/rebind never exposes a zero layer token to presenting chunks.
  3. Every acquired handle is released at most once even when release returns an error.
  4. `validAdoptionCandidate`, `canAttemptWineRelease`, and `releaseLegacyHostViewClaim`
     match `include/dxmt9/wsi_surface_protocol.hpp`.
-/

namespace Dxmt9Semantics.WsiLifecycle

-- ============================================================================
-- F-WSI-1.1: Deterministic WSI Adapter Selection Total Function
-- ============================================================================

inductive WsiAdapter where
  | wineSurfaceUnixCall
  | ownedLayer
  | extEscape
  | legacyMacdrv
  | headless
  | unavailable
  deriving DecidableEq, Repr

def WsiAdapter.toNat : WsiAdapter → Nat
  | .wineSurfaceUnixCall => 0
  | .ownedLayer => 1
  | .extEscape => 2
  | .legacyMacdrv => 3
  | .headless => 4
  | .unavailable => 5

structure WsiRuntimeCaps where
  hasUnixCallSurface : Bool
  hasOwnedLayer : Bool
  hasExtEscape : Bool
  hasLegacyMacdrv : Bool
  unixlibLoaded : Bool
  deriving DecidableEq, Repr

/-- Deterministic WSI adapter priority (`F-WSI-1.1`):
    Explicit headless targets select `Headless`; windowed HWNDs select strictly
    `WineSurfaceUnixCall > OwnedLayer > ExtEscape > LegacyMacdrv > Unavailable`,
    completely orthogonal to `unixlibLoaded` (`R-WMB-15.6`). -/
def selectWsiAdapter (caps : WsiRuntimeCaps) (headlessTarget : Bool) : WsiAdapter :=
  if headlessTarget then
    .headless
  else if caps.hasUnixCallSurface then
    .wineSurfaceUnixCall
  else if caps.hasOwnedLayer then
    .ownedLayer
  else if caps.hasExtEscape then
    .extEscape
  else if caps.hasLegacyMacdrv then
    .legacyMacdrv
  else
    .unavailable

/-- Negative control: erroneously falling back to `Headless` on a normal windowed
    HWND when no WSI adapter is available (violates fail-closed `Unavailable`). -/
def buggySelectWsiAdapterFallbackHeadless (caps : WsiRuntimeCaps) (_headlessTarget : Bool) :
    WsiAdapter :=
  if caps.hasExtEscape then .extEscape
  else if caps.hasLegacyMacdrv then .legacyMacdrv
  else .headless

/-- Matches `dxmt9::wsi::SurfaceProtocol` ordinals:
    `0=Unsupported, 1=ExtEscapeV1, 2=LegacyMacdrvSymbols, 3=Headless, 4=OwnedLayer`. -/
def selectCurrentSurfaceProtocol (escapeQuerySupported legacyQualified ownedLayerQualified : Bool) :
    Nat :=
  if escapeQuerySupported then 1
  else if legacyQualified then 2
  else if ownedLayerQualified then 4
  else 0

-- ============================================================================
-- F-WSI-1.2: Closed Surface/Layer Lifecycle FSM & Rollback
-- ============================================================================

inductive WsiSurfacePhase where
  | unbound
  | acquiring
  | active
  | rebinding
  | quiescing
  | released
  deriving DecidableEq, Repr

def WsiSurfacePhase.toNat : WsiSurfacePhase → Nat
  | .unbound => 0
  | .acquiring => 1
  | .active => 2
  | .rebinding => 3
  | .quiescing => 4
  | .released => 5

inductive WsiLifecycleEvent where
  | beginAcquire
  | acquireOk
  | acquireFail
  | beginRebind
  | rebindOk
  | rebindFail
  | beginQuiesce
  | quiesceDone
  | releaseOk
  | releaseErr
  | restoreOld
  deriving DecidableEq, Repr

structure WsiLifecycleState where
  phase : WsiSurfacePhase
  hasToken : Bool
  quiescent : Bool
  releaseAttempted : Bool
  releaseCount : Nat
  deriving DecidableEq, Repr

def WsiLifecycleState.init : WsiLifecycleState :=
  { phase := .unbound
  , hasToken := false
  , quiescent := true
  , releaseAttempted := false
  , releaseCount := 0
  }

def stepWsiLifecycle (st : WsiLifecycleState) (ev : WsiLifecycleEvent) : WsiLifecycleState :=
  match st.phase, ev with
  | .unbound, .beginAcquire =>
    { st with phase := .acquiring, hasToken := false, quiescent := true }
  | .acquiring, .acquireOk =>
    { st with phase := .active, hasToken := true, quiescent := false }
  | .acquiring, .acquireFail =>
    { st with phase := .unbound, hasToken := false, quiescent := true }
  | .active, .beginRebind =>
    { st with phase := .rebinding, quiescent := true }
  | .rebinding, .rebindOk =>
    { st with phase := .active, hasToken := true, quiescent := false }
  | .rebinding, .rebindFail =>
    { st with phase := .unbound, hasToken := false, quiescent := true }
  | .rebinding, .restoreOld =>
    if st.hasToken then
      { st with phase := .active, quiescent := false }
    else
      { st with phase := .unbound, quiescent := true }
  | .active, .restoreOld =>
    st
  | .active, .beginQuiesce =>
    { st with phase := .quiescing, quiescent := false }
  | .quiescing, .quiesceDone =>
    { st with quiescent := true }
  | .quiescing, .releaseOk =>
    if st.quiescent && !st.releaseAttempted then
      { st with phase := .released, hasToken := false,
                releaseAttempted := true, releaseCount := st.releaseCount + 1 }
    else st
  | .quiescing, .releaseErr =>
    if st.quiescent && !st.releaseAttempted then
      { st with phase := .released, hasToken := false,
                releaseAttempted := true, releaseCount := st.releaseCount + 1 }
    else st
  | _, _ => st

/-- Negative control: buggy release-error handler that fails to latch `releaseAttempted`
    and leaves phase in `quiescing`, allowing a second release attempt. -/
def buggyStepReleaseErr (st : WsiLifecycleState) : WsiLifecycleState :=
  if st.phase == .quiescing && st.quiescent then
    { st with releaseCount := st.releaseCount + 1 }
  else st

/-- Mirrors `dxmt9::wsi::validAdoptionCandidate` (`0=Unsupported, 1=ExtEscapeV1, 2=Legacy, 3=Headless, 4=OwnedLayer`). -/
def validWsiAdoptionCandidate (protocol hwnd surfaceToken layerToken : Nat)
    (releaseAttempted : Bool) : Bool :=
  if releaseAttempted then false
  else if protocol == 1 then hwnd != 0 && surfaceToken != 0 && layerToken != 0
  else if protocol == 2 then hwnd != 0 && surfaceToken == 0 && layerToken == 0
  else if protocol == 3 then surfaceToken == 0 && layerToken == 0
  else if protocol == 4 then hwnd != 0 && surfaceToken == 0 && layerToken == 0
  else false

/-- Mirrors `dxmt9::wsi::validPresenterRestoreBinding`. -/
def validWsiPresenterRestore (protocol hwnd layerToken : Nat) : Bool :=
  if protocol == 3 then layerToken == 0
  else if hwnd == 0 then false
  else if protocol == 1 then layerToken != 0
  else (protocol == 2 || protocol == 4) && layerToken == 0

/-- Mirrors `dxmt9::wsi::canAttemptWineRelease`. -/
def canAttemptWsiWineRelease (protocol surfaceToken : Nat)
    (hasAcquisitionDc unixQuiescent releaseAttempted : Bool) : Bool :=
  protocol == 1 && surfaceToken != 0 && hasAcquisitionDc && unixQuiescent && !releaseAttempted

/-- Mirrors `dxmt9::wsi::releaseLegacyHostViewClaim`. Returns `(valid, remaining, releaseHostView)`. -/
def releaseLegacyHostViewClaim (currentClaims : Nat) : Bool × Nat × Bool :=
  match currentClaims with
  | 0 => (false, 0, false)
  | n + 1 => (true, n, n == 0)

-- ============================================================================
-- Core-Only Theorems (`F-WSI-1.1`–`1.2`)
-- ============================================================================

/-- Theorem 1 (`F-WSI-1.1`): WSI adapter priority is strict, fail-closed `Unavailable`
    when unsupported, and completely orthogonal to `unixlibLoaded`. -/
theorem wsi_adapter_priority_and_unixlib_orthogonality
    (c1 c2 : WsiRuntimeCaps) (hl : Bool) :
    (c1.hasUnixCallSurface = c2.hasUnixCallSurface →
     c1.hasOwnedLayer = c2.hasOwnedLayer →
     c1.hasExtEscape = c2.hasExtEscape →
     c1.hasLegacyMacdrv = c2.hasLegacyMacdrv →
     selectWsiAdapter c1 hl = selectWsiAdapter c2 hl) ∧
    (selectWsiAdapter ⟨false, false, false, false, true⟩ false = .unavailable) ∧
    (selectWsiAdapter ⟨true, true, true, true, false⟩ false = .wineSurfaceUnixCall) ∧
    (selectWsiAdapter ⟨false, true, true, true, false⟩ false = .ownedLayer) ∧
    (selectWsiAdapter ⟨false, false, true, true, false⟩ false = .extEscape) ∧
    (selectWsiAdapter ⟨false, false, false, true, false⟩ false = .legacyMacdrv) ∧
    (selectWsiAdapter ⟨true, true, true, true, true⟩ true = .headless) := by
  refine ⟨?_, rfl, rfl, rfl, rfl, rfl, rfl⟩
  intro h1 h2 h3 h4
  simp [selectWsiAdapter, h1, h2, h3, h4]

/-- Theorem 2 (`F-WSI-1.1` negative control): Falling back to `Headless` for a windowed
    HWND with no WSI adapter violates fail-closed `Unavailable`. -/
theorem buggy_wsi_windowed_headless_fallback_refuted :
    let caps : WsiRuntimeCaps := ⟨false, false, false, false, true⟩
    selectWsiAdapter caps false = .unavailable ∧
    buggySelectWsiAdapterFallbackHeadless caps false = .headless := by
  decide

/-- Theorem 3 (`F-WSI-1.2`): Acquisition failure rolls back cleanly to `Unbound`
    with `hasToken = false` and `releaseCount = 0`. -/
theorem wsi_acquire_failure_clean_rollback :
    let s1 := stepWsiLifecycle WsiLifecycleState.init .beginAcquire
    let s2 := stepWsiLifecycle s1 .acquireFail
    s2 = WsiLifecycleState.init ∧ s2.hasToken = false ∧ s2.releaseCount = 0 := by
  decide

/-- Theorem 4 (`F-WSI-1.2`): From `Active`, quiescing and releasing (whether `releaseOk`
    or `releaseErr`) transitions to `Released` with `releaseCount = 1`, and `Released`
    is absorbing for all events (never triggers a second release). -/
theorem wsi_release_at_most_once_and_released_absorbing (ev : WsiLifecycleEvent) :
    let active := stepWsiLifecycle (stepWsiLifecycle WsiLifecycleState.init .beginAcquire) .acquireOk
    let qu := stepWsiLifecycle (stepWsiLifecycle active .beginQuiesce) .quiesceDone
    let rOk := stepWsiLifecycle qu .releaseOk
    let rErr := stepWsiLifecycle qu .releaseErr
    rOk.phase = .released ∧ rOk.releaseCount = 1 ∧ rOk.releaseAttempted = true ∧
    rErr.phase = .released ∧ rErr.releaseCount = 1 ∧ rErr.releaseAttempted = true ∧
    stepWsiLifecycle rOk ev = rOk ∧
    stepWsiLifecycle rErr ev = rErr := by
  cases ev <;> decide

/-- Theorem 5 (`F-WSI-1.2` negative control): Failing to latch `releaseAttempted` on
    `releaseErr` permits double-release (`releaseCount = 2`). -/
theorem buggy_release_error_retry_double_releases_refuted :
    let active := stepWsiLifecycle (stepWsiLifecycle WsiLifecycleState.init .beginAcquire) .acquireOk
    let qu := stepWsiLifecycle (stepWsiLifecycle active .beginQuiesce) .quiesceDone
    let b1 := buggyStepReleaseErr qu
    let b2 := buggyStepReleaseErr b1
    b2.releaseCount = 2 := by
  decide

/-- Theorem 6 (`F-WSI-1.2`): `ExtEscapeV1` adoption and presenter restore never accept
    a zero `layerToken` or zero `hwnd`. -/
theorem wsi_extescape_forbids_zero_hwnd_or_layer (hwnd surfTok layerTok : Nat) (ra : Bool) :
    (hwnd = 0 ∨ layerTok = 0 →
      validWsiAdoptionCandidate 1 hwnd surfTok layerTok ra = false ∧
      validWsiPresenterRestore 1 hwnd layerTok = false) := by
  intro h
  rcases h with hh | hl
  · cases ra <;> simp [validWsiAdoptionCandidate, validWsiPresenterRestore, hh]
  · cases ra <;> simp [validWsiAdoptionCandidate, validWsiPresenterRestore, hl]

/-- Theorem 7 (`F-WSI-1.2`): Wine release requires `ExtEscapeV1`, nonzero token,
    retained acquisition DC, Unix quiescence, and `!releaseAttempted`. -/
theorem wsi_wine_release_preconditions_exact (p tok : Nat) (dc q ra : Bool) :
    canAttemptWsiWineRelease p tok dc q ra = true ↔
      (p = 1 ∧ tok ≠ 0 ∧ dc = true ∧ q = true ∧ ra = false) := by
  unfold canAttemptWsiWineRelease
  simp only [Bool.and_eq_true, beq_iff_eq, bne_iff_ne, Bool.not_eq_true']
  grind

/-- Theorem 8 (`F-WSI-1.2`): `releaseLegacyHostViewClaim` releases the physical host
    view iff `currentClaims = 1`, and rejects `currentClaims = 0`. -/
theorem wsi_legacy_host_view_claim_final_only (n : Nat) :
    releaseLegacyHostViewClaim 0 = (false, 0, false) ∧
    (releaseLegacyHostViewClaim n).2.2 = true ↔ n = 1 := by
  cases n with
  | zero => simp [releaseLegacyHostViewClaim]
  | succ k =>
    cases k <;> simp [releaseLegacyHostViewClaim]

-- ============================================================================
-- F-WSI-1.3: Primary & Additional SwapChain Present Routing
-- ============================================================================

/-- Closed routing target for `IDirect3DSwapChain9::Present` on PE:
    both primary and additional (`CreateAdditionalSwapChain`) swapchains MUST
    route through DirectWire whenever a recorder context is active and no dirty
    region forces fallback. -/
inductive SwapChainPresentRoute where
  | directWirePrimary
  | directWireAdditional
  | legacyUnixFallback
  deriving DecidableEq, Repr

def SwapChainPresentRoute.toNat : SwapChainPresentRoute → Nat
  | .directWirePrimary => 0
  | .directWireAdditional => 1
  | .legacyUnixFallback => 2

def resolveSwapChainPresentRoute
    (isPrimary hasRecorderContext hasDirtyRegion hasBackBuffer0 : Bool) :
    SwapChainPresentRoute :=
  if !hasRecorderContext || hasDirtyRegion then
    .legacyUnixFallback
  else if isPrimary then
    .directWirePrimary
  else if hasBackBuffer0 then
    .directWireAdditional
  else
    .legacyUnixFallback

/-- Negative control: pre-fix `D3D9SwapChainImpl::Present` gated DirectWire
    routing on `isPrimary_`, dropping `CreateAdditionalSwapChain::Present` into
    `legacyUnixFallback` (a no-op under DirectWire, causing 3DMark03 black screen). -/
def buggyResolveSwapChainPresentRoute
    (isPrimary hasRecorderContext hasDirtyRegion : Bool) : SwapChainPresentRoute :=
  if isPrimary && hasRecorderContext && !hasDirtyRegion then
    .directWirePrimary
  else
    .legacyUnixFallback

/-- Theorem 9 (`F-WSI-1.3`): Both primary and additional swapchains with an
    active recorder context, no dirty region, and a valid backbuffer 0 route
    through DirectWire (never dropping to `legacyUnixFallback`). -/
theorem swapchain_present_routes_both_primary_and_additional_to_directwire
    (isPrimary hasRec hasDirty hasBb0 : Bool) :
    (resolveSwapChainPresentRoute isPrimary true false true ≠ .legacyUnixFallback) ∧
    (resolveSwapChainPresentRoute true true false hasBb0 = .directWirePrimary) ∧
    (resolveSwapChainPresentRoute false true false true = .directWireAdditional) ∧
    (hasDirty = true → resolveSwapChainPresentRoute isPrimary hasRec hasDirty hasBb0 = .legacyUnixFallback) ∧
    (hasRec = false → resolveSwapChainPresentRoute isPrimary hasRec hasDirty hasBb0 = .legacyUnixFallback) := by
  cases isPrimary <;> cases hasRec <;> cases hasDirty <;> cases hasBb0 <;> decide

/-- Theorem 10 (`F-WSI-1.3` negative control): Refutes primary-only routing that
    dropped additional swapchains (`isPrimary = false`) to `legacyUnixFallback`. -/
theorem buggy_additional_swapchain_drops_to_legacy_fallback_refuted :
    resolveSwapChainPresentRoute false true false true = .directWireAdditional ∧
    buggyResolveSwapChainPresentRoute false true false = .legacyUnixFallback ∧
    resolveSwapChainPresentRoute false true false true ≠
      buggyResolveSwapChainPresentRoute false true false := by
  decide

-- ============================================================================
-- R-BACK-6.15: MetalFX Spatial Swapchain Upscaling Policy
-- ============================================================================

/-- Clamps `dxmt9.metalFxSpatialFactor` (encoded in milli-units, `2000` = `2.0x`)
    to `[1.0, 4.0]` (`[1000, 4000]`). -/
def clampMetalFxSpatialFactorMilli (milli : Nat) : Nat :=
  max 1000 (min milli 4000)

/-- Computes the MetalFX Spatial output drawable dimension clamped to `[srcDim, maxDim]`
    (returning `0` if `srcDim == 0` or `maxDim == 0`). -/
def computeMetalFxScaledDim (srcDim factorMilli maxDim : Nat) : Nat :=
  if srcDim == 0 || maxDim == 0 then 0
  else
    let scaled := (srcDim * clampMetalFxSpatialFactorMilli factorMilli + 500) / 1000
    min maxDim (max srcDim scaled)

/-- Whether MetalFX Spatial upscaling may execute for a presented frame (`R-BACK-6.15`):
    requires config enabled, hardware support, positive dimensions, genuine upscaling
    (`dst >= src` and at least one axis strictly larger), and identity gamma ramp. -/
def metalFxSpatialEligible
    (enabled hardwareSupported : Bool)
    (srcW srcH dstW dstH : Nat) (applyGamma : Bool) : Bool :=
  enabled && hardwareSupported &&
  srcW > 0 && srcH > 0 &&
  dstW >= srcW && dstH >= srcH &&
  (dstW > srcW || dstH > srcH) &&
  !applyGamma

theorem metalfx_spatial_factor_and_dim_bounded (src milli maxD : Nat) :
    1000 ≤ clampMetalFxSpatialFactorMilli milli ∧
    clampMetalFxSpatialFactorMilli milli ≤ 4000 ∧
    (0 < src → src ≤ maxD →
      src ≤ computeMetalFxScaledDim src milli maxD ∧
      computeMetalFxScaledDim src milli maxD ≤ maxD) := by
  unfold clampMetalFxSpatialFactorMilli computeMetalFxScaledDim
  refine ⟨?_, ?_, ?_⟩
  · omega
  · omega
  · intro hs hsm
    have hcond : (src == 0 || maxD == 0) = false := by
      have h1 : (src == 0) = false := beq_false_of_ne (by omega)
      have h2 : (maxD == 0) = false := beq_false_of_ne (by omega)
      simp [h1, h2]
    simp only [hcond, Bool.false_eq_true, ↓reduceIte]
    omega

theorem metalfx_spatial_fallback_when_ineligible (srcW srcH dstW dstH : Nat) (g : Bool) :
    metalFxSpatialEligible false true srcW srcH dstW dstH g = false ∧
    metalFxSpatialEligible true false srcW srcH dstW dstH g = false ∧
    metalFxSpatialEligible true true srcW srcH srcW srcH g = false ∧
    metalFxSpatialEligible true true srcW srcH dstW dstH true = false := by
  simp [metalFxSpatialEligible]

def selectWsiAdapterFlat
    (hasUnixCallSurface hasOwnedLayer hasExtEscape hasLegacyMacdrv headlessTarget : Bool) :
    WsiAdapter :=
  selectWsiAdapter
    { hasUnixCallSurface, hasOwnedLayer, hasExtEscape, hasLegacyMacdrv, unixlibLoaded := false }
    headlessTarget

theorem selectWsiAdapterFlat_eq (caps : WsiRuntimeCaps) (headless : Bool) :
    selectWsiAdapterFlat caps.hasUnixCallSurface caps.hasOwnedLayer
      caps.hasExtEscape caps.hasLegacyMacdrv headless = selectWsiAdapter caps headless := by
  cases caps
  rfl

-- ============================================================================
-- Track C (3.9): macdrv Objective-C Handle & Layer Token Guards
-- (`src/dxmt9/present/dxmt9_presenter_macdrv.mm`)
-- ============================================================================

def isPlausibleObjCHandle (handle : Nat) : Bool :=
  handle >= 0x100000000 && (handle >>> 47) == 0 && (handle &&& 7) == 0

def canBorrowLayerToken (hwnd layerToken : Nat) : Bool :=
  hwnd != 0 && layerToken != 0

theorem plausible_objc_handle_nonzero_and_aligned (h : Nat) :
    isPlausibleObjCHandle h = true ↔ (h ≥ 0x100000000 ∧ (h >>> 47) = 0 ∧ (h &&& 7) = 0) := by
  unfold isPlausibleObjCHandle
  simp [Bool.and_eq_true, decide_eq_true_eq, beq_iff_eq, and_assoc]

theorem borrow_layer_token_forbids_zero (hwnd tok : Nat) :
    canBorrowLayerToken hwnd tok = true ↔ (hwnd ≠ 0 ∧ tok ≠ 0) := by
  unfold canBorrowLayerToken
  simp [Bool.and_eq_true, bne_iff_ne]

/-- Theorem 11 (Wave 2): Rolling back a failed rebind via `restoreOld` preserves
    an active retained old binding instead of dropping to `unbound`. -/
theorem restore_old_preserves_active_binding :
    let active := stepWsiLifecycle (stepWsiLifecycle WsiLifecycleState.init .beginAcquire) .acquireOk
    let rebinding := stepWsiLifecycle active .beginRebind
    let restored := stepWsiLifecycle rebinding .restoreOld
    restored.phase = .active ∧ restored.hasToken = true ∧ restored.releaseCount = 0 := by
  decide

/-- Theorem 12 (`OwnedLayer`): Protocol ordinal `4` sits strictly below `ExtEscapeV1`
    and `LegacyMacdrvSymbols`, requires nonzero `hwnd` with zero tokens, and never
    carries a Wine `ExtEscape` release obligation. -/
theorem wsi_owned_layer_protocol_and_no_wine_release
    (hwnd surfTok layerTok : Nat) (dc q ra : Bool) :
    selectCurrentSurfaceProtocol true true true = 1 ∧
    selectCurrentSurfaceProtocol false true true = 2 ∧
    selectCurrentSurfaceProtocol false false true = 4 ∧
    selectCurrentSurfaceProtocol false false false = 0 ∧
    (validWsiAdoptionCandidate 4 hwnd surfTok layerTok ra = true ↔
      (ra = false ∧ hwnd ≠ 0 ∧ surfTok = 0 ∧ layerTok = 0)) ∧
    (validWsiPresenterRestore 4 hwnd layerTok = true ↔ (hwnd ≠ 0 ∧ layerTok = 0)) ∧
    canAttemptWsiWineRelease 4 surfTok dc q ra = false := by
  refine ⟨rfl, rfl, rfl, rfl, ?_, ?_, ?_⟩
  · cases ra <;> simp [validWsiAdoptionCandidate, and_assoc]
  · by_cases hh : hwnd = 0 <;> simp [validWsiPresenterRestore, hh]
  · simp [canAttemptWsiWineRelease]

end Dxmt9Semantics.WsiLifecycle
