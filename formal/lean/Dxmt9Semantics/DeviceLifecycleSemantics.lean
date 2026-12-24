/-!
  # F-CORE-2.1..2.2: Device Lifecycle, Base vs. Ex Cooperative Level, `Reset` & Scene FSM

  Pure `Init`/`Std` Lean 4 formalization of the closed D3D9 / D3D9Ex device
  lifecycle state machine (`R-CORE-2.2`–`2.8`, `R-CORE-3.4`, `R-CORE-4.3`,
  `F-CORE-2.1`–`2.2`):

  1. Base D3D9 vs. D3D9Ex `TestCooperativeLevel` and `CheckDeviceState`
     separation (D3D9Ex `TestCooperativeLevel` always returns `D3D_OK`;
     `CheckDeviceState` prioritizes `D3DERR_DEVICELOST` over
     `S_PRESENT_OCCLUDED`).
  2. Closed `BeginScene` / `EndScene` 2-state toggle gated by device health.
  3. Base vs. Ex `Reset` / `ResetEx` preconditions: base `Reset` fails with
     `D3DERR_INVALIDCALL` and transitions to `NotReset` when user
     `D3DPOOL_DEFAULT` resources remain alive (`poolDefaultCount > 0`), while
     D3D9Ex never enters `NotReset` and permits `D3DPOOL_DEFAULT` survival.
  4. Successful `Reset` / `ResetEx` atomically restores `Active`, clears
     `occluded` and `inScene`, and strictly advances the device epoch.
-/

namespace Dxmt9Semantics.DeviceLifecycle

/-- Closed device cooperative-level lifecycle phase. -/
inductive DevicePhase where
  | Active
  | Lost
  | NotReset
  deriving DecidableEq, Repr

def DevicePhase.toNat : DevicePhase → Nat
  | .Active   => 0
  | .Lost     => 1
  | .NotReset => 2

def DevicePhase.ofNat? : Nat → Option DevicePhase
  | 0 => some .Active
  | 1 => some .Lost
  | 2 => some .NotReset
  | _ => none

/-- Closed HRESULT classification for device lifecycle operations. -/
inductive LifecycleOutcome where
  | Ok
  | InvalidCall
  | DeviceLost
  | DeviceNotReset
  | PresentOccluded
  deriving DecidableEq, Repr

def LifecycleOutcome.toNat : LifecycleOutcome → Nat
  | .Ok              => 0
  | .InvalidCall     => 1
  | .DeviceLost      => 2
  | .DeviceNotReset  => 3
  | .PresentOccluded => 4

/-- Closed lifecycle operation alphabet. -/
inductive LifecycleOp where
  | TestCoopLevel
  | CheckDeviceState
  | BeginScene
  | EndScene
  | Reset (validParams fsSupported backendOk : Bool)
  | ResetEx (validParams fsSupported backendOk : Bool)
  | ObserveLoss
  | ObserveOccluded
  | RecoverLoss
  deriving DecidableEq, Repr

/-- Closed device lifecycle state. -/
structure DeviceLifecycleState where
  isEx             : Bool
  phase            : DevicePhase
  occluded         : Bool
  inScene          : Bool
  poolDefaultCount : Nat
  epoch            : Nat
  deriving DecidableEq, Repr

/-- `TestCooperativeLevel()` outcome (`R-CORE-2.2`, `R-CORE-2.5`).
    D3D9Ex devices always return `D3D_OK` from `TestCooperativeLevel()`. -/
def queryCooperativeLevel (isEx : Bool) (phase : DevicePhase) : LifecycleOutcome :=
  if isEx then .Ok
  else
    match phase with
    | .Active   => .Ok
    | .Lost     => .DeviceLost
    | .NotReset => .DeviceNotReset

/-- Pre-fix buggy `TestCooperativeLevel()` ignoring `isEx` (negative control). -/
def buggyQueryCooperativeLevelIgnoresEx (phase : DevicePhase) : LifecycleOutcome :=
  match phase with
  | .Active   => .Ok
  | .Lost     => .DeviceLost
  | .NotReset => .DeviceNotReset

/-- `CheckDeviceState()` outcome (`R-CORE-2.5`): loss beats occlusion. -/
def queryCheckDeviceState (phase : DevicePhase) (occluded : Bool) : LifecycleOutcome :=
  match phase with
  | .Lost     => .DeviceLost
  | .NotReset => .DeviceNotReset
  | .Active   => if occluded then .PresentOccluded else .Ok

/-- Unified pure device phase derivation shared across PE, Provider, and Core.
    Core loss dominates; queue fail-stop or recorder poison becomes `Lost` on
    D3D9Ex and resettable `NotReset` on base D3D9; `notReset` applies only to
    base D3D9 devices. -/
def deriveDevicePhase (isEx notReset recorderPoisoned queueTerminal coreLost : Bool) :
    DevicePhase :=
  if coreLost then .Lost
  else if queueTerminal || recorderPoisoned then
    if isEx then .Lost else .NotReset
  else if notReset && !isEx then .NotReset
  else .Active

/-- Closed `BeginScene()` / `EndScene()` 2-state toggle (`R-CORE-3.4`). -/
def stepSceneToggle (isEx : Bool) (phase : DevicePhase) (inScene : Bool) (isBegin : Bool) :
    LifecycleOutcome × Bool :=
  let blocked :=
    match phase with
    | .Lost     => true
    | .NotReset => !isEx
    | .Active   => false
  if blocked then
    (.DeviceLost, inScene)
  else if isBegin then
    if inScene then (.InvalidCall, true) else (.Ok, true)
  else
    if inScene then (.Ok, false) else (.InvalidCall, false)

/-- Whether `Reset()` is blocked by live user-owned `D3DPOOL_DEFAULT` resources.
    Base D3D9 requires `poolDefaultCount == 0`; D3D9Ex allows survival. -/
def resetPoolDefaultBlocked (isEx : Bool) (poolDefaultCount : Nat) : Bool :=
  !isEx && poolDefaultCount > 0

/-- Whether a failed `Reset()` transitions the device into `NotReset`. -/
def resetFailureEntersNotReset (isEx : Bool) : Bool :=
  !isEx

/-- Complete total transition operator for `IDirect3DDevice9` / `IDirect3DDevice9Ex`. -/
def stepDeviceLifecycle (s : DeviceLifecycleState) (op : LifecycleOp) :
    LifecycleOutcome × DeviceLifecycleState :=
  match op with
  | .TestCoopLevel =>
    (queryCooperativeLevel s.isEx s.phase, s)
  | .CheckDeviceState =>
    (queryCheckDeviceState s.phase s.occluded, s)
  | .BeginScene =>
    let (hr, nextInScene) := stepSceneToggle s.isEx s.phase s.inScene true
    (hr, { s with inScene := nextInScene })
  | .EndScene =>
    let (hr, nextInScene) := stepSceneToggle s.isEx s.phase s.inScene false
    (hr, { s with inScene := nextInScene })
  | .ObserveLoss =>
    (.Ok, { s with phase := .Lost })
  | .ObserveOccluded =>
    (.Ok, { s with occluded := true })
  | .RecoverLoss =>
    (.Ok, { s with phase := if !s.isEx && s.phase == .Lost then .NotReset else s.phase })
  | .Reset validParams fsSupported backendOk =>
    if !validParams then
      (.InvalidCall, s)
    else if !fsSupported then
      let nextPhase := if resetFailureEntersNotReset s.isEx then .NotReset else s.phase
      (.InvalidCall, { s with phase := nextPhase })
    else if !s.isEx && s.phase == .Lost then
      (.DeviceLost, s)
    else if resetPoolDefaultBlocked s.isEx s.poolDefaultCount then
      -- Wine d3d9_reset_lost oracle: base Reset with live POOL_DEFAULT returns
      -- D3DERR_INVALIDCALL and places the device into DEVICENOTRESET.
      (.InvalidCall, { s with phase := .NotReset })
    else if !backendOk then
      let nextPhase := if resetFailureEntersNotReset s.isEx then .NotReset else s.phase
      (.DeviceLost, { s with phase := nextPhase })
    else
      (.Ok, { s with phase := .Active, occluded := false, inScene := false, epoch := s.epoch + 1 })
  | .ResetEx validParams fsSupported backendOk =>
    if !s.isEx then
      (.InvalidCall, s)
    else if !validParams || !fsSupported then
      (.InvalidCall, s)
    else if !backendOk then
      (.DeviceLost, s)
    else
      (.Ok, { s with phase := .Active, occluded := false, inScene := false, epoch := s.epoch + 1 })

/-- Pre-fix buggy `Reset()` ignoring `isEx` on `poolDefaultCount > 0` (negative control). -/
def buggyResetPoolDefaultCheck (poolDefaultCount : Nat) : Bool :=
  poolDefaultCount > 0

/-! ### Core-Only Theorems (`F-CORE-2.1`–`2.2`) -/

/-- **Theorem 1 (`F-CORE-2.1`)**: D3D9Ex `TestCooperativeLevel()` ALWAYS
    returns `D3D_OK` regardless of device phase (`R-CORE-2.5`). -/
theorem ex_test_cooperative_level_always_ok (phase : DevicePhase) :
    queryCooperativeLevel true phase = .Ok := by
  cases phase <;> rfl

/-- **Theorem 2 (`F-CORE-2.1` negative control)**: Pre-fix `TestCooperativeLevel`
    ignoring `isEx` violates `R-CORE-2.5` when an Ex device is lost. -/
theorem buggy_ex_test_coop_reporting_lost_refuted :
    buggyQueryCooperativeLevelIgnoresEx .Lost ≠ queryCooperativeLevel true .Lost := by
  decide

/-- **Theorem 3 (`F-CORE-2.1`)**: `CheckDeviceState()` prioritizes
    `D3DERR_DEVICELOST` over `S_PRESENT_OCCLUDED` and reports `S_PRESENT_OCCLUDED`
    when active and occluded. -/
theorem check_device_state_lost_beats_occluded :
    queryCheckDeviceState .Lost true = .DeviceLost ∧
    queryCheckDeviceState .Active true = .PresentOccluded ∧
    queryCheckDeviceState .Active false = .Ok := by
  decide

/-- **Theorem 4 (`F-CORE-2.2`)**: `BeginScene` / `EndScene` forms a closed
    2-state toggle on active devices, rejecting nested `BeginScene` and unmatched
    `EndScene` with `D3DERR_INVALIDCALL`, and rejecting both with
    `D3DERR_DEVICELOST` without mutating `inScene` when lost. -/
theorem scene_toggle_closed_and_lost_gated (isEx : Bool) (inScene : Bool) :
    stepSceneToggle isEx .Active false true = (.Ok, true) ∧
    stepSceneToggle isEx .Active true true = (.InvalidCall, true) ∧
    stepSceneToggle isEx .Active true false = (.Ok, false) ∧
    stepSceneToggle isEx .Active false false = (.InvalidCall, false) ∧
    stepSceneToggle isEx .Lost inScene true = (.DeviceLost, inScene) ∧
    stepSceneToggle isEx .Lost inScene false = (.DeviceLost, inScene) ∧
    stepSceneToggle false .NotReset inScene true = (.DeviceLost, inScene) ∧
    stepSceneToggle false .NotReset inScene false = (.DeviceLost, inScene) := by
  cases isEx <;> cases inScene <;> decide

/-- **Theorem 5 (`F-CORE-2.2`)**: On a base D3D9 device (`isEx = false`, not
    unrecoverably `Lost`), `Reset()` with `poolDefaultCount > 0` fails with
    `D3DERR_INVALIDCALL`, transitions to `NotReset`, and never advances `epoch`. -/
theorem base_reset_blocked_by_pool_default_enters_not_reset
    (s : DeviceLifecycleState)
    (hBase : s.isEx = false)
    (hNotLost : s.phase ≠ .Lost)
    (hPool : s.poolDefaultCount > 0) :
    let res := stepDeviceLifecycle s (.Reset true true true)
    res.1 = .InvalidCall ∧ res.2.phase = .NotReset ∧ res.2.epoch = s.epoch := by
  cases s with
  | mk isEx phase occluded inScene poolDefaultCount epoch =>
    simp only at hBase hNotLost hPool
    subst hBase
    cases phase with
    | Lost => exact absurd rfl hNotLost
    | Active =>
      simp [stepDeviceLifecycle, resetPoolDefaultBlocked, hPool]
    | NotReset =>
      simp [stepDeviceLifecycle, resetPoolDefaultBlocked, hPool]

/-- **Theorem 6 (`F-CORE-2.1` / `F-CORE-2.2`)**: A D3D9Ex device starting outside
    `NotReset` NEVER transitions into `NotReset` under ANY lifecycle operation. -/
theorem ex_device_never_enters_not_reset
    (s : DeviceLifecycleState) (op : LifecycleOp)
    (hEx : s.isEx = true) (hNe : s.phase ≠ .NotReset) :
    (stepDeviceLifecycle s op).2.phase ≠ .NotReset := by
  cases s with
  | mk isEx phase occluded inScene poolDefaultCount epoch =>
    simp only at hEx hNe
    subst hEx
    cases op with
    | TestCoopLevel => exact hNe
    | CheckDeviceState => exact hNe
    | BeginScene => exact hNe
    | EndScene => exact hNe
    | ObserveLoss => intro h; cases h
    | ObserveOccluded => exact hNe
    | RecoverLoss =>
      simp [stepDeviceLifecycle, hNe]
    | Reset vp fs bo =>
      cases vp <;> cases fs <;> cases bo <;>
        simp [stepDeviceLifecycle, resetFailureEntersNotReset, resetPoolDefaultBlocked, hNe]
    | ResetEx vp fs bo =>
      cases vp <;> cases fs <;> cases bo <;>
        simp [stepDeviceLifecycle, hNe]

/-- **Theorem 7 (`F-CORE-2.2` negative control)**: Pre-fix `Reset()` rejecting
    `poolDefaultCount > 0` on D3D9Ex diverges from `resetPoolDefaultBlocked`. -/
theorem buggy_ex_reset_rejecting_pool_default_refuted :
    buggyResetPoolDefaultCheck 1 ≠ resetPoolDefaultBlocked true 1 := by
  decide

/-- **Theorem 8 (`F-CORE-2.2`)**: Every successful `Reset` or `ResetEx`
    atomically restores `Active`, clears `occluded` and `inScene`, and strictly
    advances `epoch` by 1. -/
theorem successful_reset_restores_active_clears_scene_and_advances_epoch
    (s : DeviceLifecycleState) (vp fs bo : Bool) :
    ((stepDeviceLifecycle s (.Reset vp fs bo)).1 = .Ok →
      let s' := (stepDeviceLifecycle s (.Reset vp fs bo)).2
      s'.phase = .Active ∧ s'.occluded = false ∧ s'.inScene = false ∧ s'.epoch = s.epoch + 1) ∧
    ((stepDeviceLifecycle s (.ResetEx vp fs bo)).1 = .Ok →
      let s' := (stepDeviceLifecycle s (.ResetEx vp fs bo)).2
      s'.phase = .Active ∧ s'.occluded = false ∧ s'.inScene = false ∧ s'.epoch = s.epoch + 1) := by
  constructor
  · intro hOk
    cases s with
    | mk isEx phase occluded inScene poolDefaultCount epoch =>
      cases vp <;> cases fs <;> cases bo <;> cases isEx <;> cases phase <;>
        simp [stepDeviceLifecycle, resetPoolDefaultBlocked, resetFailureEntersNotReset] at hOk ⊢ <;>
        (by_cases hPool : 0 < poolDefaultCount <;> simp [hPool] at hOk ⊢)
  · intro hOk
    cases s with
    | mk isEx phase occluded inScene poolDefaultCount epoch =>
      cases vp <;> cases fs <;> cases bo <;> cases isEx <;>
        simp [stepDeviceLifecycle] at hOk ⊢

/-- **Theorem 9 (Wave 2)**: `deriveDevicePhase` never returns `NotReset` for D3D9Ex. -/
theorem derive_device_phase_ex_never_not_reset (nr rp qt cl : Bool) :
    deriveDevicePhase true nr rp qt cl ≠ .NotReset := by
  cases nr <;> cases rp <;> cases qt <;> cases cl <;> decide

/-- **Theorem 10 (Wave 2)**: On base D3D9 without core loss, a terminal queue
    maps deterministically to resettable `NotReset`. -/
theorem derive_device_phase_failstop_resettable (nr rp : Bool) :
    deriveDevicePhase false nr rp true false = .NotReset := by
  cases nr <;> cases rp <;> decide

/-- **Theorem 11 (Wave 2)**: Core loss dominates all other inputs in `deriveDevicePhase`. -/
theorem derive_device_phase_core_lost_dominates (isEx nr rp qt : Bool) :
    deriveDevicePhase isEx nr rp qt true = .Lost := by
  cases isEx <;> cases nr <;> cases rp <;> cases qt <;> decide

/-- **Theorem 12 (Wave 2)**: `RecoverLoss` transitions a base D3D9 `Lost` device
    to `NotReset` so subsequent `Reset()` can recover it. -/
theorem recover_loss_transitions_base_lost_to_not_reset (s : DeviceLifecycleState)
    (hBase : s.isEx = false) (hLost : s.phase = .Lost) :
    (stepDeviceLifecycle s .RecoverLoss).2.phase = .NotReset := by
  cases s with
  | mk isEx phase occluded inScene poolDefaultCount epoch =>
    simp only at hBase hLost
    subst hBase
    subst hLost
    simp [stepDeviceLifecycle]

end Dxmt9Semantics.DeviceLifecycle
