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

end Dxmt9Semantics.ConfigPrecedence
