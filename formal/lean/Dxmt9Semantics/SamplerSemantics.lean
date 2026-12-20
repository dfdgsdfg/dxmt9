/-!
# Phase B.2: Sampler State Translation & Cache-Key Soundness (`R-VERIF-24`)

Independent D3D9 (`Sem_D3D9`) vs Metal (`Sem_Metal`) sampler state semantics for:
- `D3DSAMP_ADDRESSU/V/W` (`D3DTADDRESS_* 1..5`)
- `D3DSAMP_MINFILTER`, `MAGFILTER`, `MIPFILTER` (`D3DTEXF_* 0..7`)
- `D3DSAMP_MAXANISOTROPY` gating (`1..16`, active only under `D3DTEXF_ANISOTROPIC`
  and disabled under shadow `depthCompare`)
- `D3DSAMP_MAXMIPLEVEL` + `SetLOD` interaction under `MIPFILTER=NONE` vs active mip
- `D3DSAMP_BORDERCOLOR` 3-way Metal approximation
- Cache-key soundness (`packDirectSamplerKey` refinement of `makeSamplerInfo`)
  and L0 fast-skip `depthCompare` soundness
-/

namespace Dxmt9Semantics.Sampler

-- ============================================================================
-- Address Mode & Filter Translation (`R-VERIF-24.1`)
-- ============================================================================

inductive D3dTexAddress where
  | wrap        -- 1
  | mirror      -- 2
  | clamp       -- 3
  | border      -- 4
  | mirrorOnce  -- 5
  deriving DecidableEq, Repr

inductive MetalSamplerAddress where
  | clampToEdge        -- 0
  | mirrorClampToEdge  -- 1
  | repeat             -- 2
  | mirrorRepeat       -- 3
  | clampToBorderColor -- 5
  deriving DecidableEq, Repr

def d3dTexAddressOfNat? : Nat → Option D3dTexAddress
  | 1 => some .wrap
  | 2 => some .mirror
  | 3 => some .clamp
  | 4 => some .border
  | 5 => some .mirrorOnce
  | _ => none

def toMetalSamplerAddress : D3dTexAddress → MetalSamplerAddress
  | .wrap       => .repeat
  | .mirror     => .mirrorRepeat
  | .clamp      => .clampToEdge
  | .border     => .clampToBorderColor
  | .mirrorOnce => .mirrorClampToEdge

def toMetalSamplerAddressNat (v : Nat) : MetalSamplerAddress :=
  match d3dTexAddressOfNat? v with
  | some a => toMetalSamplerAddress a
  | none => .clampToEdge

/-- Independent coordinate wrapping behavior class for `[0, 1]` out-of-range UVs. -/
inductive AddressBehavior where
  | tile | mirrorTile | edgeClamp | borderSample | mirrorOnceClamp
  deriving DecidableEq, Repr

def semD3d9Address : D3dTexAddress → AddressBehavior
  | .wrap => .tile
  | .mirror => .mirrorTile
  | .clamp => .edgeClamp
  | .border => .borderSample
  | .mirrorOnce => .mirrorOnceClamp

def semMetalAddress : MetalSamplerAddress → AddressBehavior
  | .repeat => .tile
  | .mirrorRepeat => .mirrorTile
  | .clampToEdge => .edgeClamp
  | .clampToBorderColor => .borderSample
  | .mirrorClampToEdge => .mirrorOnceClamp

theorem sampler_address_preserves_d3d9 (a : D3dTexAddress) :
    semMetalAddress (toMetalSamplerAddress a) = semD3d9Address a := by
  cases a <;> rfl

inductive MetalMinMagFilter where
  | nearest -- 0
  | linear  -- 1
  deriving DecidableEq, Repr

inductive MetalMipFilter where
  | notMipmapped -- 0
  | nearest      -- 1
  | linear       -- 2
  deriving DecidableEq, Repr

def toMetalMinMagFilter (d3dFilter : Nat) : MetalMinMagFilter :=
  if d3dFilter > 1 then .linear else .nearest

/-- D3D9 `D3DSAMP_MIPFILTER`: `0=NONE -> NotMipmapped`, `1=POINT -> Nearest`,
    `2=LINEAR | 3=ANISOTROPIC | 6/7=QUAD -> Linear`. -/
def toMetalMipFilter (d3dMipFilter : Nat) : MetalMipFilter :=
  if d3dMipFilter == 0 then .notMipmapped
  else if d3dMipFilter == 1 then .nearest
  else .linear

-- ============================================================================
-- Anisotropy Gating & Metal `[1, 16]` Clamping (`R-VERIF-24.2`)
-- ============================================================================

def kD3dTexfAnisotropic : Nat := 3

def clampMetalAnisotropy (raw : Nat) : Nat :=
  if raw < 1 then 1
  else if raw > 16 then 16
  else raw

/-- Effective Metal `MTLSamplerDescriptor.maxAnisotropy`:
    - Disabled (`1`) when `depthCompare = true` (hardware PCF shadow sampler).
    - Enabled (`clamp(raw, 1, 16)`) iff `minFilter == ANISOTROPIC` or
      `magFilter == ANISOTROPIC`, matching D3D9 specification.
    - Always within Metal's valid `[1, 16]` range (preventing `0` or `> 16`
      validation failures). -/
def resolveEffectiveAnisotropy (minFilter magFilter rawMaxAniso : Nat)
    (depthCompare : Bool) : Nat :=
  if depthCompare then 1
  else if minFilter == kD3dTexfAnisotropic || magFilter == kD3dTexfAnisotropic then
    clampMetalAnisotropy rawMaxAniso
  else 1

theorem sampler_anisotropy_in_metal_bounds (minF magF raw : Nat) (dc : Bool) :
    1 ≤ resolveEffectiveAnisotropy minF magF raw dc ∧
    resolveEffectiveAnisotropy minF magF raw dc ≤ 16 := by
  unfold resolveEffectiveAnisotropy clampMetalAnisotropy
  split
  · omega
  · split
    · split
      · omega
      · split <;> omega
    · omega

theorem sampler_anisotropy_gated_by_filter_and_compare (minF magF raw : Nat) (dc : Bool) :
    (dc = true → resolveEffectiveAnisotropy minF magF raw dc = 1) ∧
    (minF ≠ kD3dTexfAnisotropic → magF ≠ kD3dTexfAnisotropic →
      resolveEffectiveAnisotropy minF magF raw dc = 1) := by
  constructor
  · intro hdc; simp [resolveEffectiveAnisotropy, hdc]
  · intro hmin hmag
    unfold resolveEffectiveAnisotropy
    have h1 : (minF == kD3dTexfAnisotropic) = false := beq_false_of_ne hmin
    have h2 : (magF == kD3dTexfAnisotropic) = false := beq_false_of_ne hmag
    split
    · rfl
    · simp [h1, h2]

-- ============================================================================
-- R-BACK-3.23 / R-BACK-3.24: Forced Anisotropy Override & Fetch4 LOD Bias Guard
-- ============================================================================

def kFourCcGet4 : Nat := 0x34544547
def kFourCcGet1 : Nat := 0x31544547

/-- ATI Fetch4 sentinel check on raw `D3DSAMP_MIPMAPLODBIAS` DWORD (`'GET4'` / `'GET1'`). -/
def isFetch4Sentinel (rawBias : Nat) : Bool :=
  rawBias == kFourCcGet4 || rawBias == kFourCcGet1

/-- Pure stateless value transform for `d3d9.samplerAnisotropy` (`R-BACK-3.23`):
    - Preserves pure `POINT` (`minFilter ≤ 1 && magFilter ≤ 1`), shadow PCF
      (`depthCompare = true`), and ATI Fetch4 (`isFetch4 = true`) samplers at `1`.
    - Otherwise, when `hasOverride = true`, applies `clampMetalAnisotropy overrideLevel`
      (`0` -> `1`, `1..16` -> `[1, 16]`).
    - When `hasOverride = false`, falls back to application `resolveEffectiveAnisotropy`. -/
def resolveEffectiveAnisotropyWithOverride
    (minFilter magFilter rawMaxAniso : Nat)
    (depthCompare isFetch4 hasOverride : Bool) (overrideLevel : Nat) : Nat :=
  if depthCompare || isFetch4 || (minFilter ≤ 1 && magFilter ≤ 1) then 1
  else if hasOverride then clampMetalAnisotropy overrideLevel
  else resolveEffectiveAnisotropy minFilter magFilter rawMaxAniso false

theorem sampler_anisotropy_override_bounds_and_guards
    (minF magF raw ovr : Nat) (dc f4 hasOvr : Bool) :
    1 ≤ resolveEffectiveAnisotropyWithOverride minF magF raw dc f4 hasOvr ovr ∧
    resolveEffectiveAnisotropyWithOverride minF magF raw dc f4 hasOvr ovr ≤ 16 ∧
    (dc = true → resolveEffectiveAnisotropyWithOverride minF magF raw dc f4 hasOvr ovr = 1) ∧
    (f4 = true → resolveEffectiveAnisotropyWithOverride minF magF raw dc f4 hasOvr ovr = 1) ∧
    (minF ≤ 1 → magF ≤ 1 →
      resolveEffectiveAnisotropyWithOverride minF magF raw dc f4 hasOvr ovr = 1) := by
  refine ⟨?_, ?_, ?_, ?_, ?_⟩
  · unfold resolveEffectiveAnisotropyWithOverride resolveEffectiveAnisotropy clampMetalAnisotropy
    split
    · omega
    · split
      · split
        · omega
        · split <;> omega
      · split
        · omega
        · split
          · split
            · omega
            · split <;> omega
          · omega
  · unfold resolveEffectiveAnisotropyWithOverride resolveEffectiveAnisotropy clampMetalAnisotropy
    split
    · omega
    · split
      · split
        · omega
        · split <;> omega
      · split
        · omega
        · split
          · split
            · omega
            · split <;> omega
          · omega
  · intro hdc; simp [resolveEffectiveAnisotropyWithOverride, hdc]
  · intro hf4; simp [resolveEffectiveAnisotropyWithOverride, hf4]
  · intro hmin hmag
    have h1 : (minF ≤ 1) := hmin
    have h2 : (magF ≤ 1) := hmag
    simp [resolveEffectiveAnisotropyWithOverride, h1, h2]

theorem fetch4_sentinel_exact :
    isFetch4Sentinel kFourCcGet4 = true ∧
    isFetch4Sentinel kFourCcGet1 = true ∧
    isFetch4Sentinel 0 = false ∧
    resolveEffectiveAnisotropyWithOverride 2 2 1 false false true 16 = 16 ∧
    resolveEffectiveAnisotropyWithOverride 1 1 1 false false true 16 = 1 ∧
    resolveEffectiveAnisotropyWithOverride 2 2 1 false true true 16 = 1 := by
  decide

-- ============================================================================
-- Border Color & `MAXMIPLEVEL` + `SetLOD` Interaction (`R-VERIF-24.3`)
-- ============================================================================

inductive MetalBorderColor where
  | transparentBlack -- 0
  | opaqueBlack      -- 1
  | opaqueWhite      -- 2
  deriving DecidableEq, Repr

def toMetalBorderColor (argb : Nat) : MetalBorderColor :=
  if argb == 0xffffffff then .opaqueWhite
  else if ((argb >>> 24) &&& 0xff) == 0 then .transparentBlack
  else .opaqueBlack

theorem sampler_border_color_canonical :
    toMetalBorderColor 0x00000000 = .transparentBlack ∧
    toMetalBorderColor 0xff000000 = .opaqueBlack ∧
    toMetalBorderColor 0xffffffff = .opaqueWhite := by
  decide

structure MetalMipLodResult where
  mipFilter : MetalMipFilter
  lodMin : Nat
  lodMaxUnbounded : Bool
  lodMaxExact : Nat
  deriving DecidableEq, Repr

/-- D3D9 `MIPFILTER` + `SetLOD` + `MAXMIPLEVEL` → Metal `(mipFilter, lodMin, lodMax)`:
    - Under `MIPFILTER=NONE`: ignores `MAXMIPLEVEL` (Wine `visual.c:4795`); when
      `setLod > 0`, pins Metal `mipFilter = Nearest` with `lodMin = lodMax = setLod`
      because Metal ignores `lodMinClamp` under `NotMipmapped`.
    - Under `MIPFILTER != NONE`: `lodMin = max(setLod, maxMipLevel)`, `lodMax = ∞`. -/
def resolveMipAndLod (d3dMipFilter setLod maxMipLevel : Nat) : MetalMipLodResult :=
  let mf := toMetalMipFilter d3dMipFilter
  match mf with
  | .notMipmapped =>
    if setLod > 0 then
      ⟨.nearest, setLod, false, setLod⟩
    else
      ⟨.notMipmapped, 0, true, 0⟩
  | _ =>
    ⟨mf, max setLod maxMipLevel, true, 0⟩

theorem sampler_mip_none_ignores_max_mip_level (setLod maxMip1 maxMip2 : Nat) :
    resolveMipAndLod 0 setLod maxMip1 = resolveMipAndLod 0 setLod maxMip2 := by
  rfl

theorem sampler_mip_none_nonzero_lod_pins_exact_level (setLod maxMip : Nat) (h : setLod > 0) :
    resolveMipAndLod 0 setLod maxMip = ⟨.nearest, setLod, false, setLod⟩ := by
  unfold resolveMipAndLod toMetalMipFilter
  simp [h]

theorem sampler_mip_active_combines_max_lod (d3dMip setLod maxMip : Nat) (h : d3dMip ≠ 0) :
    let r := resolveMipAndLod d3dMip setLod maxMip
    r.lodMin = max setLod maxMip ∧ r.lodMaxUnbounded = true := by
  dsimp only [resolveMipAndLod, toMetalMipFilter]
  have h0 : (d3dMip == 0) = false := beq_false_of_ne h
  rw [h0]
  simp only [Bool.false_eq_true, ↓reduceIte]
  cases (d3dMip == 1) <;> exact ⟨rfl, rfl⟩

-- ============================================================================
-- Canonical Cache-Key Refinement & L0 Skip Guard (`R-VERIF-24.4`)
-- ============================================================================

structure SamplerRawInput where
  minFilter : Nat
  magFilter : Nat
  mipFilter : Nat
  addrU : Nat
  addrV : Nat
  addrW : Nat
  borderArgb : Nat
  maxAnisotropy : Nat
  maxMipLevel : Nat
  setLod : Nat
  depthCompare : Bool
  deriving DecidableEq, Repr

structure MetalSamplerDescModel where
  minFilter : MetalMinMagFilter
  magFilter : MetalMinMagFilter
  mipLod : MetalMipLodResult
  addrU : MetalSamplerAddress
  addrV : MetalSamplerAddress
  addrW : MetalSamplerAddress
  border : MetalBorderColor
  depthCompare : Bool
  maxAnisotropy : Nat
  deriving DecidableEq, Repr

def buildMetalSamplerDesc (inp : SamplerRawInput) : MetalSamplerDescModel :=
  let au := toMetalSamplerAddressNat inp.addrU
  let av := toMetalSamplerAddressNat inp.addrV
  let aw := toMetalSamplerAddressNat inp.addrW
  let usesBorder :=
    au == .clampToBorderColor || av == .clampToBorderColor || aw == .clampToBorderColor
  { minFilter := toMetalMinMagFilter inp.minFilter
    magFilter := toMetalMinMagFilter inp.magFilter
    mipLod := resolveMipAndLod inp.mipFilter inp.setLod inp.maxMipLevel
    addrU := au
    addrV := av
    addrW := aw
    border := if usesBorder then toMetalBorderColor inp.borderArgb else .transparentBlack
    depthCompare := inp.depthCompare
    maxAnisotropy :=
      resolveEffectiveAnisotropy inp.minFilter inp.magFilter inp.maxAnisotropy inp.depthCompare }

structure CanonicalSamplerKey where
  minF : MetalMinMagFilter
  magF : MetalMinMagFilter
  mipF : MetalMipFilter
  addrU : MetalSamplerAddress
  addrV : MetalSamplerAddress
  addrW : MetalSamplerAddress
  border : MetalBorderColor
  depthCompare : Bool
  aniso : Nat
  effLod : Nat
  deriving DecidableEq, Repr

def canonicalSamplerKey (inp : SamplerRawInput) : CanonicalSamplerKey :=
  let au := toMetalSamplerAddressNat inp.addrU
  let av := toMetalSamplerAddressNat inp.addrV
  let aw := toMetalSamplerAddressNat inp.addrW
  let usesBorder :=
    au == .clampToBorderColor || av == .clampToBorderColor || aw == .clampToBorderColor
  let mipF := toMetalMipFilter inp.mipFilter
  let effLod :=
    match mipF with
    | .notMipmapped => inp.setLod
    | _ => max inp.setLod inp.maxMipLevel
  { minF := toMetalMinMagFilter inp.minFilter
    magF := toMetalMinMagFilter inp.magFilter
    mipF := mipF
    addrU := au
    addrV := av
    addrW := aw
    border := if usesBorder then toMetalBorderColor inp.borderArgb else .transparentBlack
    depthCompare := inp.depthCompare
    aniso :=
      resolveEffectiveAnisotropy inp.minFilter inp.magFilter inp.maxAnisotropy inp.depthCompare
    effLod := effLod }

/-- **R-VERIF-24.4**: Cache-key soundness — whenever two D3D9 sampler states
    have the same `canonicalSamplerKey`, they MUST produce the exact same
    `MetalSamplerDescModel`. -/
theorem sampler_cache_key_sound (a b : SamplerRawInput)
    (hkey : canonicalSamplerKey a = canonicalSamplerKey b) :
    buildMetalSamplerDesc a = buildMetalSamplerDesc b := by
  unfold canonicalSamplerKey at hkey
  have hmin := congrArg CanonicalSamplerKey.minF hkey
  have hmag := congrArg CanonicalSamplerKey.magF hkey
  have hmip := congrArg CanonicalSamplerKey.mipF hkey
  have hau := congrArg CanonicalSamplerKey.addrU hkey
  have hav := congrArg CanonicalSamplerKey.addrV hkey
  have haw := congrArg CanonicalSamplerKey.addrW hkey
  have hbrd := congrArg CanonicalSamplerKey.border hkey
  have hdc := congrArg CanonicalSamplerKey.depthCompare hkey
  have hani := congrArg CanonicalSamplerKey.aniso hkey
  have hlod := congrArg CanonicalSamplerKey.effLod hkey
  dsimp only at hmin hmag hmip hau hav haw hbrd hdc hani hlod
  unfold buildMetalSamplerDesc
  have hmipLod : resolveMipAndLod a.mipFilter a.setLod a.maxMipLevel =
      resolveMipAndLod b.mipFilter b.setLod b.maxMipLevel := by
    unfold resolveMipAndLod
    cases hma : toMetalMipFilter a.mipFilter <;> cases hmb : toMetalMipFilter b.mipFilter
    all_goals rw [hma, hmb] at hmip hlod
    all_goals try cases hmip
    · dsimp only at hlod ⊢; rw [hlod]
    · dsimp only at hlod ⊢; rw [hlod]
    · dsimp only at hlod ⊢; rw [hlod]
  dsimp only
  rw [hmin, hmag, hmipLod, hbrd, hani, hau, hav, haw, hdc]

/-- Negative control refuting the `dxmt9_direct_metal_draw.mm:2141` L0 fast-skip
    omission: flipping `depthCompare` at identical `lod` changes the Metal
    sampler descriptor, so skipping sampler resolution when only `lod` matches
    binds a stale non-compare sampler onto a shadow map! -/
theorem sampler_l0_skip_requires_depth_compare_match :
    let base : SamplerRawInput := ⟨2, 2, 0, 3, 3, 3, 0, 1, 0, 0, false⟩
    let shadow : SamplerRawInput := { base with depthCompare := true }
    base.setLod = shadow.setLod ∧
    buildMetalSamplerDesc base ≠ buildMetalSamplerDesc shadow := by
  decide

end Dxmt9Semantics.Sampler
