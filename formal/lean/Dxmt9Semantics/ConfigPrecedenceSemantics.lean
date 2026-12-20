/-!
# Runtime Configuration Five-Tier Precedence Monoid & Namespace Isolation (`F-CFG-1.1`–`1.2`)

Formal-First models and proofs for:
- `F-CFG-1.1`: Option-override monoid (`overrideVal`, `mergeLayer`, `emptyLayer`)
  over the 5 runtime configuration tiers
  (`Default < BuiltInProfile < ConfGlobal < ConfAppSection < InlineConfig < EnvOverride`),
  proving associativity, identity, idempotence, and strict higher-tier dominance.
- `F-CFG-1.2`: Malformed-entry isolation (`none` preserves lower-tier and sibling keys),
  strict `d3d9.*`/`dxmt9.*` vs excluded `dxmt.*` namespace partition, exact numeric
  field bounds (`presentInterval`, `maxFrameRate`, `maxFrameLatency`, `shaderModel`),
  and immutable write-once cold snapshot publication across PE and Unix.
-/

namespace Dxmt9Semantics.ConfigPrecedence

-- ============================================================================
-- F-CFG-1.1: Option-Override Monoid & Five-Tier Precedence Algebra
-- ============================================================================

/-- Right-biased option override: `hi` dominates `lo` when present; `none` is identity. -/
def overrideVal {α : Type} (lo hi : Option α) : Option α :=
  match hi with
  | some v => some v
  | none => lo

/-- Key-indexed configuration layer. -/
abbrev ConfigLayer (K V : Type) := K → Option V

def emptyLayer {K V : Type} : ConfigLayer K V := fun _ => none

def mergeLayer {K V : Type} (lo hi : ConfigLayer K V) : ConfigLayer K V :=
  fun k => overrideVal (lo k) (hi k)

/-- Five-tier precedence resolution (`Default < BuiltIn < ConfGlobal < ConfApp < Inline < Env`). -/
def resolveFiveTiers {K V : Type} (defaultVal : K → V)
    (builtIn confGlobal confApp inlineCfg envOverride : ConfigLayer K V) : K → V :=
  let merged :=
    mergeLayer
      (mergeLayer
        (mergeLayer
          (mergeLayer builtIn confGlobal)
          confApp)
        inlineCfg)
      envOverride
  fun k => (merged k).getD (defaultVal k)

/-- Apply a single parsed entry (`none` = malformed/out-of-range) into a layer. -/
def applySingleEntry {K V : Type} [DecidableEq K]
    (layer : ConfigLayer K V) (key : K) (parsed : Option V) : ConfigLayer K V :=
  fun k => if k = key then overrideVal (layer k) parsed else layer k

/-- Negative control: buggy parser that resets a key to `some fallbackZero` on parse failure
    instead of `none`, clobbering lower tiers. -/
def buggyApplyMalformedClobber {K : Type} [DecidableEq K]
    (layer : ConfigLayer K Int) (key : K) (parsed : Option Int) : ConfigLayer K Int :=
  fun k => if k = key then some (parsed.getD 0) else layer k

-- ============================================================================
-- F-CFG-1.2: Namespace Partition, Numeric Bounds & Cold Snapshot Immutability
-- ============================================================================

inductive KeyNamespace where
  | d3d9
  | dxmt9
  | dxmtExcluded
  | unknown
  deriving DecidableEq, Repr

def KeyNamespace.toNat : KeyNamespace → Nat
  | .d3d9 => 0
  | .dxmt9 => 1
  | .dxmtExcluded => 2
  | .unknown => 3

def listStartsWith : List Char → List Char → Bool
  | _, [] => true
  | [], _ :: _ => false
  | x :: xs, p :: ps => x == p && listStartsWith xs ps

/-- Exact lowercase key prefix classifier (`R-CFG-1.6`) over character lists (kernel-reducible). -/
def classifyKeyChars (chars : List Char) : KeyNamespace :=
  if listStartsWith chars ['d', '3', 'd', '9', '.'] then
    .d3d9
  else if listStartsWith chars ['d', 'x', 'm', 't', '9', '.'] then
    .dxmt9
  else if listStartsWith chars ['d', 'x', 'm', 't', '.'] then
    .dxmtExcluded
  else
    .unknown

def classifyKeyNamespace (lowerKey : String) : KeyNamespace :=
  classifyKeyChars lowerKey.toList

def isAcceptedNamespace : KeyNamespace → Bool
  | .d3d9 => true
  | .dxmt9 => true
  | .dxmtExcluded => false
  | .unknown => false

/-- Negative control: loose prefix check that accepts `"dxmt"` without the `"dxmt9."`
    dot boundary and mistakenly accepts upstream DXMT `"dxmt.hud"` keys. -/
def buggyAcceptsKeyChars (chars : List Char) : Bool :=
  listStartsWith chars ['d', '3', 'd', '9', '.'] ||
  listStartsWith chars ['d', 'x', 'm', 't']

/-- Exact numeric field validators matching `src/util/config/runtime_config.cpp`. -/
def validatePresentInterval (v : Int) : Option Int :=
  if -1 ≤ v && v ≤ 4 then some v else none

def validateMaxFrameRate (v : Nat) : Option Nat :=
  if v ≤ 10000 then some v else none

def validateMaxFrameLatency (v : Nat) : Option Nat :=
  if v ≤ 16 then some v else none

def validateShaderModel (v : Nat) : Option Nat :=
  if v ≤ 3 then some v else none

def isValidPresentInterval (v : Int) : Bool := (validatePresentInterval v).isSome
def isValidMaxFrameRate (v : Nat) : Bool := (validateMaxFrameRate v).isSome
def isValidMaxFrameLatency (v : Nat) : Bool := (validateMaxFrameLatency v).isSome
def isValidShaderModel (v : Nat) : Bool := (validateShaderModel v).isSome

def clampHdrPaperWhiteNits (v : Nat) : Nat :=
  if v < 80 then 80 else if v > 1000 then 1000 else v

def clampHdrMaxNits (v : Nat) : Nat :=
  if v < 200 then 200 else if v > 10000 then 10000 else v

def isValidPresentClockMilli (v : Nat) : Bool :=
  v == 0 || (v ≥ 24000 && v ≤ 480000)

/-- Write-once cold snapshot publication (`R-CFG-1.3`): once published, further
    publish attempts leave the frozen snapshot immutable. -/
def publishColdSnapshot {S : Type} (current : Option S) (candidate : S) : Option S :=
  match current with
  | some frozen => some frozen
  | none => some candidate

-- ============================================================================
-- Core-Only Theorems (`F-CFG-1.1`–`1.2`)
-- ============================================================================

/-- Theorem 1 (`F-CFG-1.1`): `mergeLayer` with `emptyLayer` is an associative,
    idempotent monoid over arbitrary key/value types. -/
theorem merge_layer_monoid_and_idempotent {K V : Type} (a b c : ConfigLayer K V) :
    mergeLayer (mergeLayer a b) c = mergeLayer a (mergeLayer b c) ∧
    mergeLayer emptyLayer a = a ∧
    mergeLayer a emptyLayer = a ∧
    mergeLayer a a = a := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · funext k; simp only [mergeLayer, overrideVal]; cases c k <;> cases b k <;> rfl
  · funext k; simp only [mergeLayer, emptyLayer, overrideVal]; cases a k <;> rfl
  · funext k; rfl
  · funext k; simp only [mergeLayer, overrideVal]; cases a k <;> rfl

/-- Theorem 2 (`F-CFG-1.1`): Strict five-tier dominance — any higher tier setting
    `some v` determines the resolved value regardless of all lower tiers. -/
theorem five_tier_strict_dominance {K V : Type} (defVal : K → V)
    (bi cg ca inl env : ConfigLayer K V) (k : K) (v : V) :
    (env k = some v → resolveFiveTiers defVal bi cg ca inl env k = v) ∧
    (env k = none → inl k = some v → resolveFiveTiers defVal bi cg ca inl env k = v) ∧
    (env k = none → inl k = none → ca k = some v → resolveFiveTiers defVal bi cg ca inl env k = v) ∧
    (env k = none → inl k = none → ca k = none → cg k = some v →
      resolveFiveTiers defVal bi cg ca inl env k = v) ∧
    (env k = none → inl k = none → ca k = none → cg k = none → bi k = some v →
      resolveFiveTiers defVal bi cg ca inl env k = v) ∧
    (env k = none → inl k = none → ca k = none → cg k = none → bi k = none →
      resolveFiveTiers defVal bi cg ca inl env k = defVal k) := by
  refine ⟨?_, ?_, ?_, ?_, ?_, ?_⟩
  · intro he; simp [resolveFiveTiers, mergeLayer, overrideVal, he]
  · intro he hi; simp [resolveFiveTiers, mergeLayer, overrideVal, he, hi]
  · intro he hi ha; simp [resolveFiveTiers, mergeLayer, overrideVal, he, hi, ha]
  · intro he hi ha hg; simp [resolveFiveTiers, mergeLayer, overrideVal, he, hi, ha, hg]
  · intro he hi ha hg hb; simp [resolveFiveTiers, mergeLayer, overrideVal, he, hi, ha, hg, hb]
  · intro he hi ha hg hb; simp [resolveFiveTiers, mergeLayer, overrideVal, he, hi, ha, hg, hb]

/-- Theorem 3 (`F-CFG-1.2`): Malformed entries (`none`) are a no-op on the layer,
    and valid updates to key `k` never mutate any sibling key `k' ≠ k`. -/
theorem malformed_entry_no_op_and_sibling_isolation {K V : Type} [DecidableEq K]
    (layer : ConfigLayer K V) (k k' : K) (parsed : Option V) :
    applySingleEntry layer k none = layer ∧
    (k' ≠ k → applySingleEntry layer k parsed k' = layer k') := by
  constructor
  · funext x
    unfold applySingleEntry overrideVal
    split <;> rfl
  · intro hne
    simp [applySingleEntry, hne]

/-- Theorem 4 (`F-CFG-1.2` negative control): Resetting a key to `0` on parse error
    clobbers a lower-tier setting (`presentInterval = 2`), whereas option-override
    preserves `2`. -/
theorem buggy_malformed_zero_clobber_refuted :
    let lower : ConfigLayer Nat Int := fun k => if k = 0 then some 2 else none
    let clean := applySingleEntry lower 0 none
    let buggy := buggyApplyMalformedClobber lower 0 none
    clean 0 = some 2 ∧ buggy 0 = some 0 := by
  decide

/-- Theorem 5 (`F-CFG-1.2`): `d3d9.*` and `dxmt9.*` are accepted while `dxmt.*`
    is strictly classified `.dxmtExcluded` and rejected (`isAcceptedNamespace = false`). -/
theorem namespace_partition_disjoint_from_dxmt :
    classifyKeyChars ['d', '3', 'd', '9', '.', 'p'] = .d3d9 ∧
    isAcceptedNamespace (classifyKeyChars ['d', '3', 'd', '9', '.', 'p']) = true ∧
    classifyKeyChars ['d', 'x', 'm', 't', '9', '.', 'b'] = .dxmt9 ∧
    isAcceptedNamespace (classifyKeyChars ['d', 'x', 'm', 't', '9', '.', 'b']) = true ∧
    classifyKeyChars ['d', 'x', 'm', 't', '.', 'h', 'u', 'd'] = .dxmtExcluded ∧
    isAcceptedNamespace (classifyKeyChars ['d', 'x', 'm', 't', '.', 'h', 'u', 'd']) = false ∧
    (∀ cs : List Char, classifyKeyChars cs = .dxmtExcluded →
      isAcceptedNamespace (classifyKeyChars cs) = false) := by
  refine ⟨by decide, by decide, by decide, by decide, by decide, by decide, ?_⟩
  intro cs hk
  simp [hk, isAcceptedNamespace]

/-- Theorem 6 (`F-CFG-1.2` negative control): A loose `"dxmt"` prefix match
    erroneously admits upstream DXMT `"dxmt.hud"` keys, whereas `classifyKeyChars`
    excludes them. -/
theorem buggy_loose_dxmt_prefix_admits_excluded_refuted :
    let dxmtHud := ['d', 'x', 'm', 't', '.', 'h', 'u', 'd']
    isAcceptedNamespace (classifyKeyChars dxmtHud) = false ∧
    buggyAcceptsKeyChars dxmtHud = true := by
  decide

/-- Theorem 7 (`F-CFG-1.2`): Numeric configuration field validators enforce exact
    closed intervals and map out-of-range inputs to `none`. -/
theorem numeric_config_validators_exact_bounds (vi : Int) (vn : Nat) :
    ((validatePresentInterval vi).isSome = true ↔ (-1 ≤ vi ∧ vi ≤ 4)) ∧
    ((validateMaxFrameRate vn).isSome = true ↔ vn ≤ 10000) ∧
    ((validateMaxFrameLatency vn).isSome = true ↔ vn ≤ 16) ∧
    ((validateShaderModel vn).isSome = true ↔ vn ≤ 3) := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · unfold validatePresentInterval; split <;> simp_all
  · unfold validateMaxFrameRate; split <;> simp_all
  · unfold validateMaxFrameLatency; split <;> simp_all
  · unfold validateShaderModel; split <;> simp_all

/-- Theorem 8 (`F-CFG-1.2`): Write-once cold snapshot publication is immutable once
    installed (a second publication cannot alter the frozen snapshot). -/
theorem cold_snapshot_publish_immutable {S : Type} (s1 s2 : S) :
    let published := publishColdSnapshot none s1
    publishColdSnapshot published s2 = some s1 := by
  rfl

/-- Theorem 9 (`F-CFG-1.2`): HDR luminance clamps and ProMotion clock-rate bounds. -/
theorem hdr_and_clock_bounds (v : Nat) :
    (80 ≤ clampHdrPaperWhiteNits v ∧ clampHdrPaperWhiteNits v ≤ 1000) ∧
    (200 ≤ clampHdrMaxNits v ∧ clampHdrMaxNits v ≤ 10000) ∧
    (isValidPresentClockMilli v = true ↔ (v = 0 ∨ (24000 ≤ v ∧ v ≤ 480000))) := by
  refine ⟨?_, ?_, ?_⟩
  · unfold clampHdrPaperWhiteNits; split
    · omega
    · split <;> omega
  · unfold clampHdrMaxNits; split
    · omega
    · split <;> omega
  · unfold isValidPresentClockMilli; simp

-- ============================================================================
-- F-CFG-1.3 / F-CORE-5.1..5.3 / F-BACK-7.1:
-- Multi-Signal Steam-Optional App Detection & Opt-In Compatibility Guards
-- ============================================================================

/-- Canonical built-in application compatibility profile identifiers (`R-CFG-1.4`, `R-CFG-1.7`). -/
inductive AppProfileId where
  | none
  | gtaSa
  | wow
  | gtaIv
  | csgo
  | left4dead
  | halo2
  | oblivion
  | fallout3
  | falloutnv
  | postal2
  deriving DecidableEq, Repr

/-- Multi-signal Steam-optional profile resolution priority (`R-CFG-1.7`).
    `explicitDisable = true` (`dxmt9.appProfile = none`) unconditionally disables
    auto-detection. Otherwise the first non-`.none` signal wins in strict order:
    `explicitId > steamId > exeId > cmdId > markerId > parentId`. -/
def resolveAppProfilePriority (explicitDisable : Bool)
    (explicitId steamId exeId cmdId markerId parentId : AppProfileId) : AppProfileId :=
  if explicitDisable then
    .none
  else if explicitId != .none then
    explicitId
  else if steamId != .none then
    steamId
  else if exeId != .none then
    exeId
  else if cmdId != .none then
    cmdId
  else if markerId != .none then
    markerId
  else
    parentId

/-- Safe buffer lock-size expansion for `d3d9.ignoreLockBounds` (`R-CORE-3.10`, `F-CORE-5.2`).
    Never overflows `descSize`: invalid `offset > descSize` maps to `0`, enabled expands
    valid locks to `descSize - offset`, and disabled preserves exact D3D9 semantics. -/
def effectiveBufferLockSize (descSize offset reqSize : Nat) (ignoreLockBounds : Bool) : Nat :=
  if offset > descSize then
    0
  else if ignoreLockBounds then
    descSize - offset
  else if reqSize == 0 then
    descSize - offset
  else
    reqSize

/-- Negative control: buggy lock-bounds expansion that ignores `offset` and overflows
    past the end of the buffer allocation whenever `offset > 0`. -/
def buggyIgnoreLockBoundsNoOffset (descSize _offset _reqSize : Nat) : Nat :=
  descSize

/-- Eligibility gate for `d3d9.drawTimeUpload` (`R-CORE-3.11`, `F-CORE-5.3`):
    only static (`!isDynamic`), `D3DUSAGE_WRITEONLY`, non-shared buffers. -/
def usesDrawTimeUpload (enabled isDynamic isWriteOnly isShared : Bool) : Bool :=
  enabled && !isDynamic && isWriteOnly && !isShared

/-- Disjoint canonical backing buckets for `d3d9.aliasSameSizeDepth` (`R-BACK-5.17`, `F-BACK-7.1`). -/
inductive DepthAliasBucket where
  | none
  | depth16
  | depth24Or32
  deriving DecidableEq, Repr

/-- Exact guard and bucket classifier for same-size depth aliasing (`R-BACK-5.17`, `F-BACK-7.1`). -/
def classifyDepthAliasBucket (enabled isDepthStencil isShared : Bool)
    (sampleCount mipLevels : Nat) (is16BitDepth : Bool) : DepthAliasBucket :=
  if !enabled || !isDepthStencil || isShared || sampleCount != 1 || mipLevels != 1 then
    .none
  else if is16BitDepth then
    .depth16
  else
    .depth24Or32

/-- Bounds validator for `d3d9.maxDisplayResolutions` (`R-CORE-1.19`, `F-CORE-5.1`). -/
def isValidMaxDisplayResolutions (v : Nat) : Bool :=
  v ≤ 1024

/-- Effective per-format display mode cap (`0` = unlimited). -/
def effectiveDisplayModeLimit (totalCount maxResolutions : Nat) : Nat :=
  if maxResolutions == 0 then totalCount else Nat.min totalCount maxResolutions

-- ============================================================================
-- Core-Only Theorems (`F-CFG-1.3`, `F-CORE-5.1`–`5.3`, `F-BACK-7.1`)
-- ============================================================================

/-- Theorem 10 (`F-CFG-1.3`): Explicit disable unconditionally suppresses all signals,
    and absent Steam (`steamId = .none`) falls through cleanly to exe/cmdline/marker/parent. -/
theorem app_profile_priority_explicit_disable_and_dominance
    (explicitId steamId exeId cmdId markerId parentId : AppProfileId) :
    resolveAppProfilePriority true explicitId steamId exeId cmdId markerId parentId = .none ∧
    (explicitId ≠ .none →
      resolveAppProfilePriority false explicitId steamId exeId cmdId markerId parentId = explicitId) ∧
    (exeId ≠ .none →
      resolveAppProfilePriority false .none .none exeId cmdId markerId parentId = exeId) ∧
    (cmdId ≠ .none →
      resolveAppProfilePriority false .none .none .none cmdId markerId parentId = cmdId) ∧
    (markerId ≠ .none →
      resolveAppProfilePriority false .none .none .none .none markerId parentId = markerId) ∧
    resolveAppProfilePriority false .none .none .none .none .none parentId = parentId := by
  refine ⟨by simp [resolveAppProfilePriority], ?_, ?_, ?_, ?_, ?_⟩
  · intro h; simp [resolveAppProfilePriority, h]
  · intro h; simp [resolveAppProfilePriority, h]
  · intro h; simp [resolveAppProfilePriority, h]
  · intro h; simp [resolveAppProfilePriority, h]
  · simp [resolveAppProfilePriority]

/-- Theorem 11 (`F-CORE-5.2`): `effectiveBufferLockSize` preserves exact D3D9 sizing
    when disabled, and guarantees `offset + res = descSize` & `reqSize ≤ res` when enabled
    on any valid lock window. -/
theorem effective_buffer_lock_size_bounds_and_exactness
    (descSize offset reqSize : Nat) :
    (offset > descSize → effectiveBufferLockSize descSize offset reqSize true = 0) ∧
    (offset ≤ descSize →
      effectiveBufferLockSize descSize offset reqSize false =
        (if reqSize == 0 then descSize - offset else reqSize)) ∧
    (offset ≤ descSize → reqSize ≤ descSize - offset →
      let res := effectiveBufferLockSize descSize offset reqSize true
      offset + res = descSize ∧ reqSize ≤ res) := by
  refine ⟨?_, ?_, ?_⟩
  · intro h; simp [effectiveBufferLockSize, h]
  · intro h
    have hng : ¬ (offset > descSize) := by omega
    simp [effectiveBufferLockSize, hng]
  · intro hOff hReq
    have hng : ¬ (offset > descSize) := by omega
    simp only [effectiveBufferLockSize, hng, ↓reduceIte]
    omega

/-- Theorem 12 (`F-CORE-5.2` negative control): Ignoring `offset` overflows past `descSize`
    (`offset + res > descSize`) for non-zero offsets. -/
theorem buggy_ignore_lock_bounds_overflow_refuted :
    let descSize := 64
    let offset := 16
    let reqSize := 16
    offset + effectiveBufferLockSize descSize offset reqSize true = descSize ∧
    offset + buggyIgnoreLockBoundsNoOffset descSize offset reqSize > descSize := by
  decide

/-- Theorem 13 (`F-CORE-5.3`): `usesDrawTimeUpload` is strictly `false` whenever disabled,
    dynamic, non-write-only, or shared. -/
theorem draw_time_upload_guards (enabled isDynamic isWriteOnly isShared : Bool) :
    (usesDrawTimeUpload enabled isDynamic isWriteOnly isShared = true) ↔
      (enabled = true ∧ isDynamic = false ∧ isWriteOnly = true ∧ isShared = false) := by
  cases enabled <;> cases isDynamic <;> cases isWriteOnly <;> cases isShared <;> decide

/-- Theorem 14 (`F-BACK-7.1`): `classifyDepthAliasBucket` rejects disabled, non-depth,
    shared, MSAA, and multi-mip resources, and keeps 16-bit and 24/32-bit buckets disjoint. -/
theorem depth_alias_bucket_guards_and_disjointness
    (enabled isDepthStencil isShared : Bool) (sampleCount mipLevels : Nat) (is16Bit : Bool) :
    ((enabled = false ∨ isDepthStencil = false ∨ isShared = true ∨
      sampleCount ≠ 1 ∨ mipLevels ≠ 1) →
      classifyDepthAliasBucket enabled isDepthStencil isShared sampleCount mipLevels is16Bit = .none) ∧
    (classifyDepthAliasBucket true true false 1 1 true = .depth16 ∧
     classifyDepthAliasBucket true true false 1 1 false = .depth24Or32 ∧
     DepthAliasBucket.depth16 ≠ DepthAliasBucket.depth24Or32) := by
  constructor
  · intro h
    unfold classifyDepthAliasBucket
    rcases h with rfl | rfl | rfl | hs | hm
    · simp
    · simp
    · simp
    · have : (sampleCount != 1) = true := by simp [hs]
      simp [this]
    · have : (mipLevels != 1) = true := by simp [hm]
      simp [this]
  · decide

/-- Theorem 15 (`F-CORE-5.1`): `0` is identity for `effectiveDisplayModeLimit`; any positive
    cap bounds the result by both `totalCount` and `maxResolutions`. -/
theorem display_mode_cap_bounds_and_identity (totalCount maxResolutions : Nat) :
    (isValidMaxDisplayResolutions maxResolutions = true ↔ maxResolutions ≤ 1024) ∧
    effectiveDisplayModeLimit totalCount 0 = totalCount ∧
    (maxResolutions > 0 →
      effectiveDisplayModeLimit totalCount maxResolutions ≤ totalCount ∧
      effectiveDisplayModeLimit totalCount maxResolutions ≤ maxResolutions) := by
  refine ⟨?_, by simp [effectiveDisplayModeLimit], ?_⟩
  · simp [isValidMaxDisplayResolutions]
  · intro hPos
    have hnz : (maxResolutions == 0) = false := by
      cases maxResolutions with
      | zero => omega
      | succ _ => rfl
    simp only [effectiveDisplayModeLimit, hnz, Bool.false_eq_true, ↓reduceIte]
    exact ⟨Nat.min_le_left _ _, Nat.min_le_right _ _⟩

-- ============================================================================
-- F-CFG-1.4: DXVK D3D9 Compatibility Policy Predicates
-- ============================================================================

/-- Shader floating-point emulation mode (`d3d9.floatEmulation`: `auto | strict | false`). -/
inductive FloatEmulationMode where
  | auto
  | strict
  | off
  deriving DecidableEq, Repr

/-- Whether strict D3D9 zero-times-non-finite (`0 * Inf/NaN = 0`) lowering is enabled. -/
def usesStrictFloatEmulation (m : FloatEmulationMode) : Bool :=
  m == .strict

/-- Viewport-covers-attachment check with opt-in `d3d9.lenientClear` 8-pixel tolerance. -/
def viewportCoversAttachment (vpX vpY vpW vpH surfW surfH : Nat) (lenientClear : Bool) : Bool :=
  if lenientClear then
    vpX ≤ 8 && vpY ≤ 8 && vpX + vpW + 8 ≥ surfW && vpY + vpH + 8 ≥ surfH
  else
    vpX == 0 && vpY == 0 && vpW ≥ surfW && vpH ≥ surfH

/-- Base-D3D9 `Reset()` losable-resource gate parameterized by `d3d9.countLosableResources`. -/
def resetBlockedWithPolicy (isEx : Bool) (poolDefaultCount : Nat)
    (countLosableResources : Bool) : Bool :=
  countLosableResources && !isEx && poolDefaultCount > 0

/-- Lock-flag sanitization for `d3d9.allowDiscard`: clears `D3DLOCK_DISCARD` (`0x2000 = 8192`)
    when `allowDiscard = false`. -/
def effectiveBufferLockFlags (rawFlags : Nat) (allowDiscard : Bool) : Nat :=
  if !allowDiscard && ((rawFlags / 8192) % 2 == 1) then
    rawFlags - 8192
  else
    rawFlags

/-- Effective display-mode cap combining explicit `d3d9.maxDisplayResolutions` and
    `d3d9.modeCountCompatibility` (32 modes when explicit cap is `0`). -/
def effectiveModeCapWithCompat (maxDisplayResolutions : Nat) (modeCountCompat : Bool) : Nat :=
  if maxDisplayResolutions > 0 then
    maxDisplayResolutions
  else if modeCountCompat then
    32
  else
    0

-- ============================================================================
-- Core-Only Theorems (`F-CFG-1.4`)
-- ============================================================================

/-- Theorem 16 (`F-CFG-1.4`): Only `.strict` enables strict float emulation. -/
theorem strict_float_emulation_exact (m : FloatEmulationMode) :
    usesStrictFloatEmulation m = true ↔ m = .strict := by
  cases m <;> decide

/-- Theorem 17 (`F-CFG-1.4`): Disabled `lenientClear` preserves exact full-cover check,
    while enabled `lenientClear` admits up to 8-pixel viewport alignment slack. -/
theorem viewport_covers_lenient_clear_contract (vpX vpY vpW vpH surfW surfH : Nat) :
    (viewportCoversAttachment vpX vpY vpW vpH surfW surfH false = true ↔
      (vpX = 0 ∧ vpY = 0 ∧ vpW ≥ surfW ∧ vpH ≥ surfH)) ∧
    viewportCoversAttachment 4 4 1272 712 1280 720 false = false ∧
    viewportCoversAttachment 4 4 1272 712 1280 720 true = true := by
  refine ⟨?_, by decide, by decide⟩
  simp [viewportCoversAttachment, and_assoc]

/-- Theorem 18 (`F-CFG-1.4`): `countLosableResources = false` or D3D9Ex never blocks `Reset()`. -/
theorem reset_blocked_policy_exact (isEx : Bool) (cnt : Nat) :
    resetBlockedWithPolicy isEx cnt false = false ∧
    resetBlockedWithPolicy true cnt true = false ∧
    (resetBlockedWithPolicy false cnt true = true ↔ cnt > 0) := by
  cases isEx <;> simp [resetBlockedWithPolicy]

/-- Theorem 19 (`F-CFG-1.4`): `allowDiscard = true` is identity and `allowDiscard = false`
    clears the `0x2000` (`D3DLOCK_DISCARD`) bit. -/
theorem effective_buffer_lock_flags_discard_bit (rawFlags : Nat) :
    effectiveBufferLockFlags rawFlags true = rawFlags ∧
    (effectiveBufferLockFlags rawFlags false / 8192) % 2 = 0 := by
  constructor
  · simp [effectiveBufferLockFlags]
  · unfold effectiveBufferLockFlags
    by_cases h : (rawFlags / 8192) % 2 = 1
    · simp only [Bool.not_false, Bool.true_and, h, beq_self_eq_true, ↓reduceIte]
      omega
    · have hne : ((rawFlags / 8192) % 2 == 1) = false := by
        simp [h]
      simp only [Bool.not_false, Bool.true_and, hne, Bool.false_eq_true, ↓reduceIte]
      omega

/-- Theorem 20 (`F-CFG-1.4`): Explicit `maxDisplayResolutions > 0` takes precedence over
    `modeCountCompatibility`, which otherwise yields `32`. -/
theorem effective_mode_cap_compat_exact (cap : Nat) (compat : Bool) :
    (cap > 0 → effectiveModeCapWithCompat cap compat = cap) ∧
    effectiveModeCapWithCompat 0 true = 32 ∧
    effectiveModeCapWithCompat 0 false = 0 := by
  refine ⟨?_, by decide, by decide⟩
  intro h
  simp [effectiveModeCapWithCompat, h]

end Dxmt9Semantics.ConfigPrecedence
