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
  else if tableMode != 0 then (tableMode, 0)
  else if vertexMode != 0 then (vertexMode, 1)
  else (0, 0)

def encodeFogConfig (fog : Nat × Nat) : Nat :=
  if fog.1 == 0 then 0
  else if fog.2 != 0 then 4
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
    (psMajor < 3 → fogEnable = true → tableMode ≠ 0 →
      resolveEffectiveFfpFog psMajor fogEnable tableMode vertexMode = (tableMode, 0)) := by
  refine ⟨?_, ?_, ?_⟩
  · intro h; simp [resolveEffectiveFfpFog, h]
  · intro h
    unfold resolveEffectiveFfpFog resolveFragmentFog
    split <;> rfl
  · intro hps hen htab
    have hnot : ¬ (psMajor ≥ 3) := by omega
    have htb : (tableMode != 0) = true := by
      cases tableMode with
      | zero => exact absurd rfl htab
      | succ _ => rfl
    simp [resolveEffectiveFfpFog, resolveFragmentFog, hnot, hen, htb]

end Dxmt9Semantics.Shader
