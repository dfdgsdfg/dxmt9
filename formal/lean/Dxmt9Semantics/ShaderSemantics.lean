import Dxmt9Semantics.Rat

/-!
# Priority 2: Shader Constant, Address-Clamp & ALU Semantic Soundness (`R-VERIF-19`)

Independent D3D9 shader execution semantics (`Sem_D3D9`) vs dxmt9 MSL and Direct
AIR lowering models (`Translate` -> `Sem_Metal`) for:
- `def` float-constant overlay path-independence across `(Static | Relative) × (Flat | DirectBanked)`
- Relative address `a0.x` and scratch array index clamping
- D3D9 `dxmt9_mul` (`0 * NaN/Inf = 0`), `cmp`, `slt`/`sge`, and `sat`
- `makeFsVolatile` / `resolveFragmentAlphaTestMode` and FFP fog gating
-/

namespace Dxmt9Semantics.Shader

open RatQ

-- ============================================================================
-- Relative Address & Scratch Index Clamping (`R-VERIF-19.2`)
-- ============================================================================

def clampConstIdx (base : Nat) (a0 : Int) (maxIdx : Nat) : Nat :=
  let raw : Int := (base : Int) + a0
  if raw ≤ 0 then 0
  else if raw ≥ (maxIdx : Int) then maxIdx
  else raw.toNat

def clampScratchIdx (idx : Int) (count : Nat) : Nat :=
  if count == 0 then 0
  else if idx ≤ 0 then 0
  else if idx ≥ (count - 1 : Int) then count - 1
  else idx.toNat

theorem const_idx_clamp_bounds (base : Nat) (a0 : Int) (maxIdx : Nat) :
    clampConstIdx base a0 maxIdx ≤ maxIdx := by
  dsimp only [clampConstIdx]
  split
  · omega
  · split <;> omega

theorem const_idx_clamp_exact (base : Nat) (a0 : Int) (maxIdx : Nat)
    (hlo : 0 ≤ (base : Int) + a0) (hhi : (base : Int) + a0 ≤ (maxIdx : Int)) :
    clampConstIdx base a0 maxIdx = ((base : Int) + a0).toNat := by
  dsimp only [clampConstIdx]
  split
  · omega
  · split <;> omega

theorem scratch_idx_in_bounds (idx : Int) (count : Nat) (hc : 0 < count) :
    clampScratchIdx idx count < count := by
  dsimp only [clampScratchIdx]
  have hne : (count == 0) = false := by
    cases count with
    | zero => omega
    | succ _ => rfl
  rw [hne]
  simp only [Bool.false_eq_true, ↓reduceIte]
  split
  · omega
  · split <;> omega

-- ============================================================================
-- `def` Constant Overlay Path-Independence (`R-VERIF-19.1`)
-- ============================================================================

/-- Look up the last matching `def cK = v` (matching sequential emission overwrite
    in `defFloatDynConsts` / MSL `cdef` overlay). -/
def lookupDefLast (defs : List (Nat × Int)) (idx : Nat) : Option Int :=
  defs.foldl (fun acc kv => if kv.1 == idx then some kv.2 else acc) none

/-- Independent D3D9 float-constant reference semantics (`Sem_D3D9`):
    effective index `idx = clamp(base + relAddr, 0, maxIdx)`; if shader `def`
    defines `idx`, its value overrides the host uniform table. -/
def semD3d9LoadConstFloat (host : Nat → Int) (defs : List (Nat × Int))
    (base : Nat) (relAddr : Option Int) (maxIdx : Nat) : Int :=
  let idx := match relAddr with
    | none => min base maxIdx
    | some a0 => clampConstIdx base a0 maxIdx
  match lookupDefLast defs idx with
  | some v => v
  | none => host idx

/-- Direct AIR `select` overlay loop (emitted in `dxmt9_shader_air_ops.cpp`):
    starts with loaded buffer value `acc` and overlays every `(k, v)` in `defs`. -/
def applyDefSelectOverlay (defs : List (Nat × Int)) (idx : Nat) (baseVal : Int) : Int :=
  defs.foldl (fun acc kv => if idx == kv.1 then kv.2 else acc) baseVal

private theorem applyDefSelectOverlay_eq_lookup (defs : List (Nat × Int)) (idx : Nat)
    (baseVal : Int) :
    applyDefSelectOverlay defs idx baseVal =
      match lookupDefLast defs idx with
      | some v => v
      | none => baseVal := by
  unfold applyDefSelectOverlay lookupDefLast
  have hgen : ∀ (ds : List (Nat × Int)) (accOpt : Option Int),
      ds.foldl (fun acc kv => if idx == kv.1 then kv.2 else acc)
               (match accOpt with | some v => v | none => baseVal) =
      match ds.foldl (fun acc kv => if kv.1 == idx then some kv.2 else acc) accOpt with
      | some v => v
      | none => baseVal := by
    intro ds
    induction ds with
    | nil => intro accOpt; rfl
    | cons hd tl ih =>
      intro accOpt
      simp only [List.foldl]
      have hbeq : (idx == hd.1) = (hd.1 == idx) := by
        cases h : (idx == hd.1)
        · have hne : idx ≠ hd.1 := by simpa using h
          have : (hd.1 == idx) = false := beq_false_of_ne (Ne.symm hne)
          exact this.symm
        · have heq : idx = hd.1 := by simpa using h
          simp [heq]
      rw [hbeq]
      cases hmatch : (hd.1 == idx)
      · exact ih accOpt
      · exact ih (some hd.2)
  exact hgen defs none

/-- Direct VS constant bank mapping (`dxmt9_vs_const_banks.hpp`):
    bank 0..7 are 32-register slices for `[0, 256)`. -/
def bankOf (reg : Nat) : Nat := reg / 32
def bankLocalOf (reg : Nat) : Nat := reg % 32

def bankLoad (host : Nat → Int) (reg : Nat) : Int :=
  host (bankOf reg * 32 + bankLocalOf reg)

private theorem bankLoad_eq_host (host : Nat → Int) (reg : Nat) :
    bankLoad host reg = host reg := by
  unfold bankLoad bankOf bankLocalOf
  have h : reg / 32 * 32 + reg % 32 = reg := by omega
  rw [h]

/-- Lowering 1: Static load (MSL / Direct AIR compile-time `def` fold). -/
def lowerConstStatic (host : Nat → Int) (defs : List (Nat × Int))
    (base maxIdx : Nat) : Int :=
  let idx := min base maxIdx
  applyDefSelectOverlay defs idx (host idx)

/-- Lowering 2: Direct AIR flat-buffer relative load (`!useDirectBanks`, fixed
    in `dxmt9_shader_air_emitter.cpp` + `dxmt9_shader_air_ops.cpp`). -/
def lowerConstAirFlatRelative (host : Nat → Int) (defs : List (Nat × Int))
    (base : Nat) (a0 : Int) (maxIdx : Nat) : Int :=
  let idx := clampConstIdx base a0 maxIdx
  applyDefSelectOverlay defs idx (host idx)

/-- Lowering 3: Direct AIR banked relative load (`useDirectBanks`). -/
def lowerConstAirBankedRelative (host : Nat → Int) (defs : List (Nat × Int))
    (base : Nat) (a0 : Int) (maxIdx : Nat) : Int :=
  let idx := clampConstIdx base a0 maxIdx
  applyDefSelectOverlay defs idx (bankLoad host idx)

/-- Lowering 4: MSL backend load (`dxmt9_shader_runtime_msl.cpp` `cdef` overlay). -/
def lowerConstMsl (host : Nat → Int) (defs : List (Nat × Int))
    (base : Nat) (relAddr : Option Int) (maxIdx : Nat) : Int :=
  let idx := match relAddr with
    | none => min base maxIdx
    | some a0 => clampConstIdx base a0 maxIdx
  applyDefSelectOverlay defs idx (host idx)

theorem static_def_overlay_sound (host : Nat → Int) (defs : List (Nat × Int))
    (base maxIdx : Nat) :
    lowerConstStatic host defs base maxIdx =
      semD3d9LoadConstFloat host defs base none maxIdx := by
  unfold lowerConstStatic semD3d9LoadConstFloat
  exact applyDefSelectOverlay_eq_lookup defs (min base maxIdx) (host (min base maxIdx))

theorem flat_relative_def_overlay_sound (host : Nat → Int) (defs : List (Nat × Int))
    (base : Nat) (a0 : Int) (maxIdx : Nat) :
    lowerConstAirFlatRelative host defs base a0 maxIdx =
      semD3d9LoadConstFloat host defs base (some a0) maxIdx := by
  unfold lowerConstAirFlatRelative semD3d9LoadConstFloat
  exact applyDefSelectOverlay_eq_lookup defs (clampConstIdx base a0 maxIdx)
    (host (clampConstIdx base a0 maxIdx))

theorem banked_relative_def_overlay_sound (host : Nat → Int) (defs : List (Nat × Int))
    (base : Nat) (a0 : Int) (maxIdx : Nat) :
    lowerConstAirBankedRelative host defs base a0 maxIdx =
      semD3d9LoadConstFloat host defs base (some a0) maxIdx := by
  dsimp only [lowerConstAirBankedRelative, semD3d9LoadConstFloat]
  rw [bankLoad_eq_host]
  exact applyDefSelectOverlay_eq_lookup defs (clampConstIdx base a0 maxIdx)
    (host (clampConstIdx base a0 maxIdx))

theorem dual_backend_const_load_equiv (host : Nat → Int) (defs : List (Nat × Int))
    (base : Nat) (a0 : Int) (maxIdx : Nat) :
    lowerConstAirFlatRelative host defs base a0 maxIdx =
      lowerConstMsl host defs base (some a0) maxIdx ∧
    lowerConstAirBankedRelative host defs base a0 maxIdx =
      lowerConstMsl host defs base (some a0) maxIdx := by
  have hmsl : lowerConstMsl host defs base (some a0) maxIdx =
      semD3d9LoadConstFloat host defs base (some a0) maxIdx := by
    unfold lowerConstMsl semD3d9LoadConstFloat
    exact applyDefSelectOverlay_eq_lookup defs (clampConstIdx base a0 maxIdx)
      (host (clampConstIdx base a0 maxIdx))
  rw [hmsl]
  exact ⟨flat_relative_def_overlay_sound host defs base a0 maxIdx,
         banked_relative_def_overlay_sound host defs base a0 maxIdx⟩

-- ============================================================================
-- D3D9 Shader ALU Semantic Laws (`R-VERIF-19.3`)
-- ============================================================================

inductive ExtVal where
  | zero
  | finite (v : RatQ) (hNonZero : v.num ≠ 0)
  | inf (neg : Bool)
  | nan

def ieeeMul (a b : ExtVal) : ExtVal :=
  match a, b with
  | .nan, _ | _, .nan => .nan
  | .zero, .inf _ | .inf _, .zero => .nan
  | .zero, _ | _, .zero => .zero
  | .inf sa, .inf sb => .inf (sa != sb)
  | .inf sa, .finite v _ => .inf (sa != (v.num < 0))
  | .finite v _, .inf sb => .inf ((v.num < 0) != sb)
  | .finite va ha, .finite vb hb =>
    .finite (RatQ.mul va vb) (Int.mul_ne_zero ha hb)

/-- D3D9 guarded multiply (`dxmt9_mul`: `(a == 0 || b == 0) ? 0 : a * b`). -/
def d3d9Mul (a b : ExtVal) : ExtVal :=
  match a, b with
  | .zero, _ | _, .zero => .zero
  | _, _ => ieeeMul a b

theorem d3d9_mul_zero_absorbs_nan_inf (x : ExtVal) :
    d3d9Mul .zero x = .zero ∧ d3d9Mul x .zero = .zero := by
  cases x <;> constructor <;> rfl

theorem d3d9_mul_finite_exact (va vb : RatQ) (ha : va.num ≠ 0) (hb : vb.num ≠ 0) :
    d3d9Mul (.finite va ha) (.finite vb hb) =
      ieeeMul (.finite va ha) (.finite vb hb) := rfl

def d3d9Cmp (s0 s1 s2 : RatQ) : RatQ :=
  if RatQ.le RatQ.zero s0 then s1 else s2

def d3d9Slt (a b : RatQ) : RatQ :=
  if RatQ.lt a b then RatQ.one else RatQ.zero

def d3d9Sge (a b : RatQ) : RatQ :=
  if RatQ.le b a then RatQ.one else RatQ.zero

def d3d9Sat (x : RatQ) : RatQ :=
  if RatQ.le x RatQ.zero then RatQ.zero
  else if RatQ.le RatQ.one x then RatQ.one
  else x

theorem d3d9_cmp_threshold_sound (s0 s1 s2 : RatQ) :
    (RatQ.le RatQ.zero s0 → d3d9Cmp s0 s1 s2 = s1) ∧
    (RatQ.lt s0 RatQ.zero → d3d9Cmp s0 s1 s2 = s2) ∧
    (d3d9Cmp RatQ.zero s1 s2 = s1) := by
  refine ⟨?_, ?_, ?_⟩
  · intro h; simp [d3d9Cmp, h]
  · intro h
    have hnot : ¬ RatQ.le RatQ.zero s0 := by
      unfold RatQ.le RatQ.lt RatQ.zero RatQ.ofInt at *; omega
    simp [d3d9Cmp, hnot]
  · simp [d3d9Cmp, RatQ.le, RatQ.zero, RatQ.ofInt]

theorem d3d9_slt_sge_complement (a b : RatQ) :
    RatQ.add (d3d9Slt a b) (d3d9Sge a b) ≈ RatQ.one := by
  unfold d3d9Slt d3d9Sge
  by_cases h : RatQ.lt a b
  · have hnot : ¬ RatQ.le b a := by unfold RatQ.lt RatQ.le at *; omega
    simp [h, hnot, RatQ.add, RatQ.eqv, RatQ.one, RatQ.zero, RatQ.ofInt]
  · have hge : RatQ.le b a := by unfold RatQ.lt RatQ.le at *; omega
    simp [h, hge, RatQ.add, RatQ.eqv, RatQ.one, RatQ.zero, RatQ.ofInt]

theorem d3d9_sat_bounds_and_idempotent (x : RatQ) :
    RatQ.le RatQ.zero (d3d9Sat x) ∧
    RatQ.le (d3d9Sat x) RatQ.one ∧
    d3d9Sat (d3d9Sat x) = d3d9Sat x := by
  by_cases h0 : RatQ.le x RatQ.zero
  · have hsat : d3d9Sat x = RatQ.zero := by simp [d3d9Sat, h0]
    rw [hsat]
    refine ⟨?_, ?_, ?_⟩
    · decide
    · decide
    · simp [d3d9Sat, RatQ.le, RatQ.zero, RatQ.ofInt]
  · by_cases h1 : RatQ.le RatQ.one x
    · have hsat : d3d9Sat x = RatQ.one := by simp [d3d9Sat, h0, h1]
      rw [hsat]
      refine ⟨?_, ?_, ?_⟩
      · decide
      · decide
      · simp [d3d9Sat, RatQ.le, RatQ.zero, RatQ.one, RatQ.ofInt]
    · have hsat : d3d9Sat x = x := by simp [d3d9Sat, h0, h1]
      rw [hsat]
      have hlt0 : RatQ.le RatQ.zero x := by
        unfold RatQ.le RatQ.zero RatQ.ofInt at *; omega
      have hlt1 : RatQ.le x RatQ.one := by
        unfold RatQ.le RatQ.one RatQ.ofInt at *; omega
      exact ⟨hlt0, hlt1, hsat⟩

-- ============================================================================
-- Alpha-Test `FsVolatile` & FFP Fog Resolution (`R-VERIF-19.4`)
-- ============================================================================

/-- Independent D3D9 alpha-test pass predicate (`D3DCMPFUNC` 1..8). -/
def semD3d9AlphaTestPass (enabled : Bool) (func : Nat) (alpha ref : Int) : Bool :=
  if !enabled then true
  else match func with
  | 1 => false            -- NEVER
  | 2 => alpha < ref      -- LESS
  | 3 => alpha == ref     -- EQUAL
  | 4 => alpha ≤ ref      -- LESSEQUAL
  | 5 => alpha > ref      -- GREATER
  | 6 => alpha != ref     -- NOTEQUAL
  | 7 => alpha ≥ ref      -- GREATEREQUAL
  | _ => true             -- ALWAYS (8) / default

/-- Production `dxmt9::state::makeFsVolatile` alpha-test field (with debug off). -/
def makeFsVolatileAlphaTest (enabled : Bool) (func : Nat) : Nat :=
  if enabled then func else 0

/-- Production `dxmt9::state::resolveFragmentAlphaTestMode` token (`0` or `1..7`). -/
def resolveFragmentAlphaTestMode (enabled : Bool) (func : Nat) : Nat :=
  if !enabled then 0
  else if 1 ≤ func && func ≤ 7 then func
  else 0

/-- Metal shader switch in `dxmt9_ffp_shaders.cpp` / `dxmt9_shader_runtime_msl.cpp`. -/
def semMetalAlphaTestPass (encoded : Nat) (alpha ref : Int) : Bool :=
  if encoded == 0 then true
  else match encoded with
  | 1 => false
  | 2 => alpha < ref
  | 3 => alpha == ref
  | 4 => alpha ≤ ref
  | 5 => alpha > ref
  | 6 => alpha != ref
  | 7 => alpha ≥ ref
  | _ => true

theorem fs_volatile_alpha_test_preserves_d3d9 (enabled : Bool) (func : Nat)
    (alpha ref : Int) :
    semMetalAlphaTestPass (makeFsVolatileAlphaTest enabled func) alpha ref =
      semD3d9AlphaTestPass enabled func alpha ref := by
  cases enabled
  · rfl
  · cases func with
    | zero => rfl
    | succ f =>
      match f with
      | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | _ + 8 => rfl

theorem alpha_test_mode_token_preserves_d3d9 (enabled : Bool) (func : Nat)
    (alpha ref : Int) :
    semMetalAlphaTestPass (resolveFragmentAlphaTestMode enabled func) alpha ref =
      semD3d9AlphaTestPass enabled func alpha ref := by
  cases enabled
  · rfl
  · match func with
    | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | _ + 8 => rfl

/-- Production `resolveFragmentFog` + `pixelShaderAllowsFfpFog` (`dxmt9_draw_state.cpp`). -/
def resolveFragmentFog (fogEnable : Bool) (tableMode vertexMode : Nat) : Nat × Nat :=
  if !fogEnable then (0, 0)
  else if 1 ≤ tableMode && tableMode ≤ 3 then (tableMode, 0)
  else if 1 ≤ vertexMode && vertexMode ≤ 3 then (vertexMode, 1)
  else (0, 1)

def encodeFogConfig (fog : Nat × Nat) : Nat :=
  if fog.2 != 0 then 4
  else if 1 ≤ fog.1 && fog.1 ≤ 3 then fog.1
  else 0

def resolveEffectiveFfpFog (psMajor : Nat) (fogEnable : Bool)
    (tableMode vertexMode : Nat) : Nat × Nat :=
  if psMajor ≥ 3 then (0, 0)
  else resolveFragmentFog fogEnable tableMode vertexMode

theorem ffp_fog_resolution_sound (psMajor : Nat) (fogEnable : Bool)
    (tableMode vertexMode : Nat) :
    (psMajor ≥ 3 → resolveEffectiveFfpFog psMajor fogEnable tableMode vertexMode = (0, 0)) ∧
    (!fogEnable → resolveEffectiveFfpFog psMajor fogEnable tableMode vertexMode = (0, 0)) ∧
    (psMajor < 3 → fogEnable = true → 1 ≤ tableMode ∧ tableMode ≤ 3 →
      resolveEffectiveFfpFog psMajor fogEnable tableMode vertexMode = (tableMode, 0)) ∧
    (psMajor < 3 → fogEnable = true → tableMode = 0 → vertexMode = 0 →
      resolveEffectiveFfpFog psMajor fogEnable tableMode vertexMode = (0, 1) ∧
      encodeFogConfig (resolveFragmentFog fogEnable tableMode vertexMode) = 4) := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · intro h; simp [resolveEffectiveFfpFog, h]
  · intro h
    unfold resolveEffectiveFfpFog resolveFragmentFog
    split <;> rfl
  · intro hps hen ⟨ht1, ht3⟩
    have hnot : ¬ (psMajor ≥ 3) := by omega
    have htb : ((1 ≤ tableMode && tableMode ≤ 3) = true) := by
      simp [ht1, ht3]
    simp [resolveEffectiveFfpFog, resolveFragmentFog, hnot, hen, htb]
  · intro hps hen ht hv
    have hnot : ¬ (psMajor ≥ 3) := by omega
    subst ht hv
    simp [resolveEffectiveFfpFog, resolveFragmentFog, encodeFogConfig, hnot, hen]

-- ============================================================================
-- SM3.0 VS->PS Varying Semantic Linkage (`R-VERIF-19.5`)
-- ============================================================================

/-!
Formal model of `src/dxmt9/shader/dxmt9_shader_varying_linkage.hpp` over the
complete finite D3D9 SM3.0 semantic domain `D3DDECLUSAGE (Fin 14) × usageIndex
(Fin 16)` (224 semantics). Proves:
- Round-trip soundness: every SM3.0 interpolator recorded by PS liveness
  resolves to a live Metal `user(locn)` (never `FallbackZero` / `FallbackTexDefault`).
- Injectivity / no-collision: any two distinct SM3.0 interpolators resolve to
  strictly distinct Metal `user(locn)` slots (`COLOR2 ≠ COLOR1`, `TANGENT0 ≠ TEXCOORD0`).
- Hardware slot budget: every `user(locn)` is `< 30` and disjoint from system
  outputs (`PointSize0 = 11`, `ClipDistance = 31`).
- Untrimmed preservation: `DXMT9_TRIM_UNUSED_VARYINGS=0` (`mergeUntrimmedVsOutLayout`)
  preserves every live SM3.0 varying slot identically.
- UE3 `FVertexFactoryInterpolants` regression (`COLOR0, COLOR1, COLOR2, TANGENT0,
  NORMAL0`) and legacy `COLOR2 -> SecondaryColor / FallbackZero` bug refutation.
-/

def kMaxVsOutTexcoords : Nat := 16
def kMaxVsOutExtraVaryings : Nat := 10
def kColor0Locn : Nat := 0
def kColor1Locn : Nat := 1
def kFog0Locn : Nat := 10
def kPointSize0Locn : Nat := 11
def kClipDistanceLocn : Nat := 31

def texcoordLocn (tcIdx : Nat) : Nat :=
  if tcIdx < 8 then 2 + tcIdx else 12 + (tcIdx - 8)

def extraVaryingLocn (extraIdx : Nat) : Nat :=
  20 + extraIdx

inductive Sm3VaryingKind where
  | position0
  | pointSize0
  | color0
  | color1
  | texcoord
  | fog0
  | extra
  deriving DecidableEq, Repr

def classifySm3Varying (usage usageIndex : Nat) : Sm3VaryingKind :=
  match usage with
  | 0 | 9 => if usageIndex == 0 then .position0 else .extra
  | 4 => if usageIndex == 0 then .pointSize0 else .extra
  | 5 => if usageIndex < kMaxVsOutTexcoords then .texcoord else .extra
  | 10 =>
    if usageIndex == 0 then .color0
    else if usageIndex == 1 then .color1
    else .extra
  | 11 => if usageIndex == 0 then .fog0 else .extra
  | _ => .extra

def isSm3Interpolator (usage usageIndex : Nat) : Bool :=
  match classifySm3Varying usage usageIndex with
  | .position0 => false
  | .pointSize0 => false
  | .color0 => true
  | .color1 => true
  | .texcoord => true
  | .fog0 => true
  | .extra => true

inductive ResolvedVaryingKind where
  | systemPosition
  | systemPointSize
  | locnFloat4
  | locnScalarF32
  | fallbackOne
  | fallbackZero
  | fallbackTexDefault
  deriving DecidableEq, Repr

structure ResolvedVaryingSlot where
  kind : ResolvedVaryingKind
  locn : Nat
  extraSlot : Int
  deriving DecidableEq, Repr

def ResolvedVaryingSlot.isLiveLocn (s : ResolvedVaryingSlot) : Bool :=
  s.kind == .locnFloat4 || s.kind == .locnScalarF32

structure ExtraSem where
  usage : Nat
  usageIndex : Nat
  deriving DecidableEq, Repr

def ExtraSem.lt (a b : ExtraSem) : Bool :=
  a.usage < b.usage || (a.usage == b.usage && a.usageIndex < b.usageIndex)

structure VsOutLayoutModel where
  texcoordMask : Nat := 0
  color : Bool := false
  secondaryColor : Bool := false
  fogFactor : Bool := false
  pointSize : Bool := false
  extraVaryings : List ExtraSem := []
  deriving DecidableEq, Repr

def fullVsOutLayoutModel : VsOutLayoutModel :=
  { texcoordMask := 0xff, color := true, secondaryColor := true, fogFactor := true,
    pointSize := true, extraVaryings := [] }

def findExtraSlotAux (xs : List ExtraSem) (target : ExtraSem) (idx : Nat) : Option Nat :=
  match xs with
  | [] => none
  | x :: rest => if x == target then some idx else findExtraSlotAux rest target (idx + 1)

def findExtraSlot (xs : List ExtraSem) (u i : Nat) : Option Nat :=
  findExtraSlotAux xs ⟨u, i⟩ 0

def insertSortedUnique (xs : List ExtraSem) (e : ExtraSem) : List ExtraSem :=
  match xs with
  | [] => [e]
  | x :: rest =>
    if x == e then x :: rest
    else if e.lt x then e :: x :: rest
    else x :: insertSortedUnique rest e

def insertExtraVaryingModel (l : VsOutLayoutModel) (u i : Nat) : VsOutLayoutModel :=
  match findExtraSlot l.extraVaryings u i with
  | some _ => l
  | none =>
    if l.extraVaryings.length ≥ kMaxVsOutExtraVaryings then l
    else { l with extraVaryings := insertSortedUnique l.extraVaryings ⟨u, i⟩ }

def recordLiveSm3Varying (l : VsOutLayoutModel) (u i : Nat) : VsOutLayoutModel :=
  match classifySm3Varying u i with
  | .position0 | .pointSize0 => l
  | .color0 => { l with color := true }
  | .color1 => { l with secondaryColor := true }
  | .texcoord => { l with texcoordMask := l.texcoordMask ||| (1 <<< i) }
  | .fog0 => { l with fogFactor := true }
  | .extra => insertExtraVaryingModel l u i

def mergeUntrimmedVsOutLayout (live : VsOutLayoutModel) : VsOutLayoutModel :=
  { fullVsOutLayoutModel with
    texcoordMask := fullVsOutLayoutModel.texcoordMask ||| (live.texcoordMask &&& 0xff00)
    extraVaryings := live.extraVaryings }

def resolveSm3VaryingSlot (l : VsOutLayoutModel) (u i : Nat) : ResolvedVaryingSlot :=
  match classifySm3Varying u i with
  | .position0 => ⟨.systemPosition, 0, -1⟩
  | .pointSize0 => ⟨.systemPointSize, kPointSize0Locn, -1⟩
  | .color0 => if l.color then ⟨.locnFloat4, kColor0Locn, -1⟩ else ⟨.fallbackOne, 0, -1⟩
  | .color1 => if l.secondaryColor then ⟨.locnFloat4, kColor1Locn, -1⟩ else ⟨.fallbackZero, 0, -1⟩
  | .texcoord =>
    if i < kMaxVsOutTexcoords && ((l.texcoordMask >>> i) &&& 1) != 0 then
      ⟨.locnFloat4, texcoordLocn i, -1⟩
    else ⟨.fallbackTexDefault, 0, -1⟩
  | .fog0 => if l.fogFactor then ⟨.locnScalarF32, kFog0Locn, -1⟩ else ⟨.fallbackOne, 0, -1⟩
  | .extra =>
    match findExtraSlot l.extraVaryings u i with
    | some slot => ⟨.locnFloat4, extraVaryingLocn slot, Int.ofNat slot⟩
    | none => if u == 10 then ⟨.fallbackZero, 0, -1⟩ else ⟨.fallbackTexDefault, 0, -1⟩

/-- Every valid D3D9 SM3.0 interpolator `(u, i) ∈ Fin 14 × Fin 16` recorded into
    a `VsOutLayoutModel` resolves to a live Metal `user(locn)` (never fallback zero). -/
theorem sm3_varying_roundtrip_sound :
    ∀ u : Fin 14, ∀ i : Fin 16,
      isSm3Interpolator u.val i.val = true →
        let l := recordLiveSm3Varying {} u.val i.val
        let r := resolveSm3VaryingSlot l u.val i.val
        r.isLiveLocn = true ∧ r.locn < 30 ∧ r.locn ≠ kPointSize0Locn ∧ r.locn ≠ kClipDistanceLocn := by
  decide

private theorem findExtraSlotAux_ge_base (xs : List ExtraSem) (t : ExtraSem)
    (base slot : Nat) (h : findExtraSlotAux xs t base = some slot) :
    base ≤ slot := by
  induction xs generalizing base with
  | nil => simp [findExtraSlotAux] at h
  | cons x rest ih =>
    simp only [findExtraSlotAux] at h
    split at h
    · cases h; exact Nat.le_refl _
    · have := ih (base + 1) h; omega

private theorem findExtraSlotAux_lt_length (xs : List ExtraSem) (t : ExtraSem)
    (base slot : Nat) (h : findExtraSlotAux xs t base = some slot) :
    slot < base + xs.length := by
  induction xs generalizing base with
  | nil => simp [findExtraSlotAux] at h
  | cons x rest ih =>
    simp only [findExtraSlotAux] at h
    split at h
    · cases h; simp
    · have := ih (base + 1) h
      simp; omega

private theorem findExtraSlotAux_index_eq (xs : List ExtraSem) (t1 t2 : ExtraSem)
    (base s : Nat) (h1 : findExtraSlotAux xs t1 base = some s)
    (h2 : findExtraSlotAux xs t2 base = some s) :
    t1 = t2 := by
  induction xs generalizing base with
  | nil => simp [findExtraSlotAux] at h1
  | cons x rest ih =>
    simp only [findExtraSlotAux] at h1 h2
    split at h1
    · rename_i heq1
      split at h2
      · rename_i heq2
        exact (beq_iff_eq.mp heq1).symm.trans (beq_iff_eq.mp heq2)
      · cases h1
        have := findExtraSlotAux_ge_base rest t2 (s + 1) s h2
        omega
    · split at h2
      · cases h2
        have := findExtraSlotAux_ge_base rest t1 (s + 1) s h1
        omega
      · exact ih (base + 1) h1 h2

private theorem classify_color0_iff (u : Fin 14) (i : Fin 16) :
    classifySm3Varying u.val i.val = .color0 → u.val = 10 ∧ i.val = 0 := by
  revert u i; decide

private theorem classify_color1_iff (u : Fin 14) (i : Fin 16) :
    classifySm3Varying u.val i.val = .color1 → u.val = 10 ∧ i.val = 1 := by
  revert u i; decide

private theorem classify_texcoord_iff (u : Fin 14) (i : Fin 16) :
    classifySm3Varying u.val i.val = .texcoord → u.val = 5 := by
  revert u i; decide

private theorem classify_fog0_iff (u : Fin 14) (i : Fin 16) :
    classifySm3Varying u.val i.val = .fog0 → u.val = 11 ∧ i.val = 0 := by
  revert u i; decide

private theorem resolveSm3VaryingSlot_live_cases (l : VsOutLayoutModel)
    (u : Fin 14) (i : Fin 16)
    (hlive : (resolveSm3VaryingSlot l u.val i.val).isLiveLocn = true) :
    (u.val = 10 ∧ i.val = 0 ∧ (resolveSm3VaryingSlot l u.val i.val).locn = 0) ∨
    (u.val = 10 ∧ i.val = 1 ∧ (resolveSm3VaryingSlot l u.val i.val).locn = 1) ∨
    (u.val = 5 ∧ (resolveSm3VaryingSlot l u.val i.val).locn = texcoordLocn i.val) ∨
    (u.val = 11 ∧ i.val = 0 ∧ (resolveSm3VaryingSlot l u.val i.val).locn = 10) ∨
    (∃ slot, findExtraSlot l.extraVaryings u.val i.val = some slot ∧
             (resolveSm3VaryingSlot l u.val i.val).locn = 20 + slot) := by
  unfold resolveSm3VaryingSlot at hlive ⊢
  cases hc : classifySm3Varying u.val i.val
  · simp [hc, ResolvedVaryingSlot.isLiveLocn] at hlive
  · simp [hc, ResolvedVaryingSlot.isLiveLocn] at hlive
  · have ⟨hu, hi⟩ := classify_color0_iff u i hc
    cases hcol : l.color
    · simp [hc, hcol, ResolvedVaryingSlot.isLiveLocn] at hlive
    · left; exact ⟨hu, hi, by simp [kColor0Locn]⟩
  · have ⟨hu, hi⟩ := classify_color1_iff u i hc
    cases hsec : l.secondaryColor
    · simp [hc, hsec, ResolvedVaryingSlot.isLiveLocn] at hlive
    · right; left; exact ⟨hu, hi, by simp [kColor1Locn]⟩
  · have hu := classify_texcoord_iff u i hc
    simp only [hc] at hlive
    split at hlive
    · rename_i htc
      right; right; left; exact ⟨hu, by dsimp only; rw [htc]; rfl⟩
    · simp [ResolvedVaryingSlot.isLiveLocn] at hlive
  · have ⟨hu, hi⟩ := classify_fog0_iff u i hc
    cases hfog : l.fogFactor
    · simp [hc, hfog, ResolvedVaryingSlot.isLiveLocn] at hlive
    · right; right; right; left; exact ⟨hu, hi, by simp [kFog0Locn]⟩
  · cases hf : findExtraSlot l.extraVaryings u.val i.val with
    | none =>
      simp only [hc, hf] at hlive
      by_cases hu10 : (u.val == 10) = true <;> simp [hu10, ResolvedVaryingSlot.isLiveLocn] at hlive
    | some slot =>
      right; right; right; right
      exact ⟨slot, rfl, by simp [extraVaryingLocn]⟩

/-- Global injectivity / no-collision over ANY `VsOutLayoutModel` and ALL `224 × 224`
    D3D9 SM3.0 semantic pairs: whenever two semantics `(u1, i1)` and `(u2, i2)` both
    resolve to live Metal `user(locn)` slots with the same `locn`, they MUST be the
    exact same `(usage, usageIndex)` (`u1 = u2 ∧ i1 = i2`). -/
theorem sm3_varying_pair_disjoint_locations (l : VsOutLayoutModel)
    (u1 : Fin 14) (i1 : Fin 16) (u2 : Fin 14) (i2 : Fin 16)
    (hl1 : (resolveSm3VaryingSlot l u1.val i1.val).isLiveLocn = true)
    (hl2 : (resolveSm3VaryingSlot l u2.val i2.val).isLiveLocn = true)
    (heq : (resolveSm3VaryingSlot l u1.val i1.val).locn =
           (resolveSm3VaryingSlot l u2.val i2.val).locn) :
    u1.val = u2.val ∧ i1.val = i2.val := by
  have hlt1 : i1.val < 16 := i1.isLt
  have hlt2 : i2.val < 16 := i2.isLt
  have c1 := resolveSm3VaryingSlot_live_cases l u1 i1 hl1
  have c2 := resolveSm3VaryingSlot_live_cases l u2 i2 hl2
  rcases c1 with ⟨hu1, hi1, hl1'⟩ | ⟨hu1, hi1, hl1'⟩ | ⟨hu1, hl1'⟩ | ⟨hu1, hi1, hl1'⟩ | ⟨s1, hf1, hl1'⟩ <;>
  rcases c2 with ⟨hu2, hi2, hl2'⟩ | ⟨hu2, hi2, hl2'⟩ | ⟨hu2, hl2'⟩ | ⟨hu2, hi2, hl2'⟩ | ⟨s2, hf2, hl2'⟩
  all_goals rw [hl1', hl2'] at heq
  all_goals try (simp only [texcoordLocn] at heq; split at heq <;> try split at heq)
  all_goals try omega
  -- Only extra vs extra remains:
  have hs : s1 = s2 := by omega
  subst hs
  have hsem := findExtraSlotAux_index_eq l.extraVaryings ⟨u1.val, i1.val⟩ ⟨u2.val, i2.val⟩ 0 s1 hf1 hf2
  exact ⟨congrArg ExtraSem.usage hsem, congrArg ExtraSem.usageIndex hsem⟩

/-- Hardware slot budget for arbitrary valid `VsOutLayoutModel` (`extraVaryings.length ≤ 10`):
    every resolved live `user(locn)` satisfies `locn < 30`, `locn ≠ 11 (PointSize)`,
    and `locn ≠ 31 (ClipDistance)` — preventing the `TEXCOORD8 (12) == ClipDistance (12)`
    class of collisions and guaranteeing Apple Silicon's 31-attribute limit. -/
theorem sm3_varying_location_in_metal_budget (l : VsOutLayoutModel)
    (hlen : l.extraVaryings.length ≤ kMaxVsOutExtraVaryings)
    (u : Fin 14) (i : Fin 16) :
    let r := resolveSm3VaryingSlot l u.val i.val
    r.isLiveLocn = true →
      r.locn < 30 ∧ r.locn ≠ kPointSize0Locn ∧ r.locn ≠ kClipDistanceLocn := by
  intro r hlive
  have hi : i.val < 16 := i.isLt
  have hcases := resolveSm3VaryingSlot_live_cases l u i hlive
  rcases hcases with ⟨_, _, hl⟩ | ⟨_, _, hl⟩ | ⟨_, hl⟩ | ⟨_, _, hl⟩ | ⟨slot, hf, hl⟩
  · dsimp only [r]; rw [hl]; decide
  · dsimp only [r]; rw [hl]; decide
  · dsimp only [r]; rw [hl]; simp only [texcoordLocn, kPointSize0Locn, kClipDistanceLocn]; split <;> omega
  · dsimp only [r]; rw [hl]; decide
  · have hlt : slot < l.extraVaryings.length := by
      simpa using findExtraSlotAux_lt_length l.extraVaryings ⟨u.val, i.val⟩ 0 slot hf
    dsimp only [r]; rw [hl]
    simp only [kPointSize0Locn, kClipDistanceLocn, kMaxVsOutExtraVaryings] at hlen ⊢
    omega

/-- `DXMT9_TRIM_UNUSED_VARYINGS=0` (`mergeUntrimmedVsOutLayout`) preserves every live
    SM3.0 interpolator at its exact same Metal `user(locn)` slot (including `TEXCOORD8..15`
    and `COLOR2+` / `NORMAL` / `TANGENT` / `BINORMAL`). -/
theorem sm3_untrimmed_preserves_all_live_varyings :
    ∀ u : Fin 14, ∀ i : Fin 16,
      isSm3Interpolator u.val i.val = true →
        let live := recordLiveSm3Varying {} u.val i.val
        let untrimmed := mergeUntrimmedVsOutLayout live
        resolveSm3VaryingSlot untrimmed u.val i.val = resolveSm3VaryingSlot live u.val i.val := by
  decide

/-- UE3 `FVertexFactoryInterpolants` regression theorem: `COLOR0`, `COLOR1`, `COLOR2`,
    `TANGENT0`, and `NORMAL0` resolve to 5 pairwise-distinct Metal locations (`0, 1, 20,
    21, 22`), identically regardless of declaration order. -/
theorem sm3_ue3_color2_and_tangent_order_independent :
    let l1 := [⟨10, 0⟩, ⟨10, 1⟩, ⟨10, 2⟩, ⟨6, 0⟩, ⟨3, 0⟩].foldl
      (fun acc (p : ExtraSem) => recordLiveSm3Varying acc p.usage p.usageIndex) {}
    let l2 := [⟨3, 0⟩, ⟨10, 2⟩, ⟨6, 0⟩, ⟨10, 1⟩, ⟨10, 0⟩].foldl
      (fun acc (p : ExtraSem) => recordLiveSm3Varying acc p.usage p.usageIndex) {}
    l1 = l2 ∧
    resolveSm3VaryingSlot l1 10 0 = ⟨.locnFloat4, 0, -1⟩ ∧
    resolveSm3VaryingSlot l1 10 1 = ⟨.locnFloat4, 1, -1⟩ ∧
    resolveSm3VaryingSlot l1 3 0 = ⟨.locnFloat4, 20, 0⟩ ∧
    resolveSm3VaryingSlot l1 6 0 = ⟨.locnFloat4, 21, 1⟩ ∧
    resolveSm3VaryingSlot l1 10 2 = ⟨.locnFloat4, 22, 2⟩ := by
  decide

/-- Counterexample refuting the pre-fix SM3.0 router where `vs_3_0` collapsed
    `COLOR2` into `SecondaryColor` (`locn 1`) and `ps_3_0` substituted `FallbackZero`
    for `COLOR2`: proves both VS collision (`COLOR2 == COLOR1`) and PS zero-drop. -/
def legacyBrokenPsColorSlot (usageIndex : Nat) : ResolvedVaryingSlot :=
  if usageIndex == 0 then ⟨.locnFloat4, 0, -1⟩
  else if usageIndex == 1 then ⟨.locnFloat4, 1, -1⟩
  else ⟨.fallbackZero, 0, -1⟩

def legacyBrokenVsColorLocn (usageIndex : Nat) : Nat :=
  if usageIndex == 0 then 0 else 1

theorem sm3_legacy_color2_bug_refuted :
    legacyBrokenVsColorLocn 2 = legacyBrokenVsColorLocn 1 ∧
    legacyBrokenPsColorSlot 2 = ⟨.fallbackZero, 0, -1⟩ ∧
    (resolveSm3VaryingSlot (recordLiveSm3Varying {} 10 2) 10 2).isLiveLocn = true := by
  decide

/-- Flat extraction wrapper over `resolveSm3VaryingSlot` accepting already-extracted
    `VSOutLayout` fields (`extraSlot < 0` means absent). -/
def resolveSm3VaryingSlotFlat (hasColor hasSecondary hasFog : Bool)
    (texcoordMask : Nat) (extraSlot : Int) (usage usageIndex : Nat) : ResolvedVaryingSlot :=
  match classifySm3Varying usage usageIndex with
  | .position0 => ⟨.systemPosition, 0, -1⟩
  | .pointSize0 => ⟨.systemPointSize, kPointSize0Locn, -1⟩
  | .color0 => if hasColor then ⟨.locnFloat4, kColor0Locn, -1⟩ else ⟨.fallbackOne, 0, -1⟩
  | .color1 => if hasSecondary then ⟨.locnFloat4, kColor1Locn, -1⟩ else ⟨.fallbackZero, 0, -1⟩
  | .texcoord =>
    if usageIndex < kMaxVsOutTexcoords && ((texcoordMask >>> usageIndex) &&& 1) != 0 then
      ⟨.locnFloat4, texcoordLocn usageIndex, -1⟩
    else ⟨.fallbackTexDefault, 0, -1⟩
  | .fog0 => if hasFog then ⟨.locnScalarF32, kFog0Locn, -1⟩ else ⟨.fallbackOne, 0, -1⟩
  | .extra =>
    if extraSlot >= 0 then ⟨.locnFloat4, extraVaryingLocn extraSlot.toNat, extraSlot⟩
    else if usage == 10 then ⟨.fallbackZero, 0, -1⟩
    else ⟨.fallbackTexDefault, 0, -1⟩

theorem resolveSm3VaryingSlotFlat_eq_resolveSm3VaryingSlot (l : VsOutLayoutModel) (u i : Nat) :
    let extraSlot := match findExtraSlot l.extraVaryings u i with
      | some s => Int.ofNat s
      | none => -1
    resolveSm3VaryingSlotFlat l.color l.secondaryColor l.fogFactor l.texcoordMask extraSlot u i =
      resolveSm3VaryingSlot l u i := by
  unfold resolveSm3VaryingSlotFlat resolveSm3VaryingSlot
  dsimp only
  cases classifySm3Varying u i <;> try rfl
  cases findExtraSlot l.extraVaryings u i with
  | none =>
    simp only [show ¬((-1 : Int) >= 0) by decide, ↓reduceIte]
  | some s =>
    have hge : (Int.ofNat s : Int) ≥ 0 := Int.natCast_nonneg s
    simp only [hge, ↓reduceIte]
    rfl

/-- Closed sum-type ADT matching `dxmt9::shaders::generated::Sm3ResolvedVarying`
    (`std::variant<...>`). -/
inductive Sm3ResolvedVarying where
  | systemPosition
  | systemPointSize
  | locnFloat4 (locn : Nat) (extraSlot : Int)
  | locnScalarF32 (locn : Nat)
  | fallbackOne
  | fallbackZero
  | fallbackTexDefault
  deriving DecidableEq, Repr

def resolveSm3VaryingAdtFlat (hasColor hasSecondary hasFog : Bool)
    (texcoordMask : Nat) (extraSlot : Int) (usage usageIndex : Nat) : Sm3ResolvedVarying :=
  let slot := resolveSm3VaryingSlotFlat hasColor hasSecondary hasFog texcoordMask extraSlot usage usageIndex
  match slot.kind with
  | .systemPosition => .systemPosition
  | .systemPointSize => .systemPointSize
  | .locnFloat4 => .locnFloat4 slot.locn slot.extraSlot
  | .locnScalarF32 => .locnScalarF32 slot.locn
  | .fallbackOne => .fallbackOne
  | .fallbackZero => .fallbackZero
  | .fallbackTexDefault => .fallbackTexDefault

theorem resolveSm3VaryingAdtFlat_matches_slot (hasColor hasSecondary hasFog : Bool)
    (texcoordMask : Nat) (extraSlot : Int) (usage usageIndex : Nat) :
    let s := resolveSm3VaryingSlotFlat hasColor hasSecondary hasFog texcoordMask extraSlot usage usageIndex
    match resolveSm3VaryingAdtFlat hasColor hasSecondary hasFog texcoordMask extraSlot usage usageIndex with
    | .systemPosition => s.kind = .systemPosition
    | .systemPointSize => s.kind = .systemPointSize
    | .locnFloat4 l e => s.kind = .locnFloat4 ∧ s.locn = l ∧ s.extraSlot = e
    | .locnScalarF32 l => s.kind = .locnScalarF32 ∧ s.locn = l
    | .fallbackOne => s.kind = .fallbackOne
    | .fallbackZero => s.kind = .fallbackZero
    | .fallbackTexDefault => s.kind = .fallbackTexDefault := by
  unfold resolveSm3VaryingAdtFlat
  dsimp only
  cases (resolveSm3VaryingSlotFlat hasColor hasSecondary hasFog texcoordMask extraSlot usage usageIndex).kind <;>
    simp

end Dxmt9Semantics.Shader
