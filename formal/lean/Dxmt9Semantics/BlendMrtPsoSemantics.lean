import Dxmt9Semantics.StateFormatSemantics

/-!
  # F-BACK-1.1..1.3: MRT Blend, `SEPARATEALPHABLEND`, `COLORWRITEENABLE`, `MULTISAMPLEMASK` & PSO Key Canonicalization

  Formally verifies the complete per-RT Metal blend attachment key resolution,
  PSO canonicalization, `MULTISAMPLEMASK` gating, and `AlphaToCoverage` FourCC
  rules shared by `dxmt9_pipeline_key.cpp` and `core_constants.hpp`:

  - `canonicalizeBlendKey` is idempotent, masks `colorWriteMask` to 4 bits
    (`& 0xf`), resets inactive blend ops/factors to `(Add, One, Zero)`, and zeroes
    unattached RTs (`pixelFormat = 0`) — refuting the pre-fix PSO cache fanout
    bug where `COLORWRITEENABLE = 0xFFFFFFFF` vs `0xF` hashed to distinct PSOs.
  - `resolveBlendKey` unifies `makeBlendAttachmentKeysImpl` and
    `makeDirectShaderVariantKey`, preserving `resolveLegacyBothBlendPair`
    independently across RGB and Alpha lanes under `SEPARATEALPHABLENDENABLE`.
  - `multisampleMaskActive` handles `sampleCount ≤ 1`, `2..31`, and `≥ 32` without
    shift UB.
  - `alphaToCoverageEnabled` proves the exact `ATOC`/`A2M1`/`A2M0` FourCC contract.

  Pure `Init`/`Std` — zero `Mathlib`, zero custom axioms.
-/

namespace Dxmt9Semantics.BlendMrtPso

open Dxmt9Semantics.StateFormat

def kBlendOpAdd     : Nat := 1
def kBlendFactorZero : Nat := 1
def kBlendFactorOne  : Nat := 2

def kFourCcAtoc : Nat := 0x434F5441
def kFourCcA2M1 : Nat := 0x314D3241
def kFourCcA2M0 : Nat := 0x304D3241

/-- Canonical per-RT Metal blend attachment key (matches `BlendAttachmentKey`). -/
structure BlendKey where
  pixelFormat   : Nat
  blendEnabled  : Bool
  rgbOp         : Nat
  alphaOp       : Nat
  srcRgb        : Nat
  dstRgb        : Nat
  srcAlpha      : Nat
  dstAlpha      : Nat
  colorWriteMask : Nat
  deriving DecidableEq, Repr

/-- Default unattached blend attachment key (`pixelFormat = 0`). -/
def emptyBlendKey : BlendKey :=
  { pixelFormat := 0
    blendEnabled := false
    rgbOp := kBlendOpAdd
    alphaOp := kBlendOpAdd
    srcRgb := kBlendFactorOne
    dstRgb := kBlendFactorZero
    srcAlpha := kBlendFactorOne
    dstAlpha := kBlendFactorZero
    colorWriteMask := 0xf }

/-- Metal Apple Silicon blendability predicate on raw `MTLPixelFormat` numeric IDs.
    Matches `FormatCapsSemantics.lean`: `A8Unorm=1`, `RG32Float=105`, and
    `RGBA32Float=125` are not blendable on Apple GPU families (`R32Float=55` IS
    blendable on Apple7+/Mac2 and advertised with `postPsBlend := true`). -/
def metalPixelFormatIsBlendable (pixelFormat : Nat) : Bool :=
  pixelFormat != 0 && pixelFormat != 1 && pixelFormat != 105 && pixelFormat != 125

/-- Canonicalize a `BlendKey` for Metal PSO caching:
    - Unattached RT (`pixelFormat = 0`) collapses to `emptyBlendKey`.
    - `colorWriteMask` is masked to 4 bits (`% 16`, i.e. `& 0xf`).
    - Non-blendable formats (Float32) or `blendEnabled = false` disable blend
      and collapse ops/factors to `(Add, One, Zero)`. -/
def canonicalizeBlendKey (k : BlendKey) : BlendKey :=
  if k.pixelFormat == 0 then
    emptyBlendKey
  else if !k.blendEnabled || !metalPixelFormatIsBlendable k.pixelFormat then
    { k with
      blendEnabled := false
      rgbOp := kBlendOpAdd
      alphaOp := kBlendOpAdd
      srcRgb := kBlendFactorOne
      dstRgb := kBlendFactorZero
      srcAlpha := kBlendFactorOne
      dstAlpha := kBlendFactorZero
      colorWriteMask := k.colorWriteMask % 16 }
  else
    { k with colorWriteMask := k.colorWriteMask % 16 }

/-- Pre-fix `canonicalizeBlendAttachmentKey` omitted `colorWriteMask & 0xfu`. -/
def buggyCanonicalizeBlendKey (k : BlendKey) : BlendKey :=
  if k.pixelFormat == 0 then emptyBlendKey
  else if !k.blendEnabled then
    { k with
      rgbOp := kBlendOpAdd
      alphaOp := kBlendOpAdd
      srcRgb := kBlendFactorOne
      dstRgb := kBlendFactorZero
      srcAlpha := kBlendFactorOne
      dstAlpha := kBlendFactorZero }
  else k

/-- Legacy D3D9 `BOTHSRCALPHA (12)` / `BOTHINVSRCALPHA (13)` pair resolution
    over raw D3DBLEND numeric codes (matches `StateFormat.resolveLegacyBothBlendPair`). -/
def resolveLegacyBothPairNat (rawSrc rawDst : Nat) : Nat × Nat :=
  if rawSrc == 12 then (5, 6)
  else if rawSrc == 13 then (6, 5)
  else (rawSrc, rawDst)

/-- Single-source resolution of a per-RT `BlendKey` from D3D9 render states,
    unifying `makeBlendAttachmentKeysImpl` and `makeDirectShaderVariantKey`. -/
def resolveBlendKey (pixelFormat : Nat) (blendEnabled separateAlpha : Bool)
    (rawRgbOp rawAlphaOp rawSrcRgb rawDstRgb rawSrcAlpha rawDstAlpha rawWriteMask : Nat) :
    BlendKey :=
  if pixelFormat == 0 then
    emptyBlendKey
  else if !blendEnabled || !metalPixelFormatIsBlendable pixelFormat then
    { pixelFormat := pixelFormat
      blendEnabled := false
      rgbOp := kBlendOpAdd
      alphaOp := kBlendOpAdd
      srcRgb := kBlendFactorOne
      dstRgb := kBlendFactorZero
      srcAlpha := kBlendFactorOne
      dstAlpha := kBlendFactorZero
      colorWriteMask := rawWriteMask % 16 }
  else
    let (sRgb, dRgb) := resolveLegacyBothPairNat rawSrcRgb rawDstRgb
    let aOp := if separateAlpha then rawAlphaOp else rawRgbOp
    let (sAlpha, dAlpha) :=
      if separateAlpha then resolveLegacyBothPairNat rawSrcAlpha rawDstAlpha
      else (sRgb, dRgb)
    { pixelFormat := pixelFormat
      blendEnabled := true
      rgbOp := rawRgbOp
      alphaOp := aOp
      srcRgb := sRgb
      dstRgb := dRgb
      srcAlpha := sAlpha
      dstAlpha := dAlpha
      colorWriteMask := rawWriteMask % 16 }

/-- `D3DRS_MULTISAMPLEMASK` active predicate for PSO key and fragment volatile gating. -/
def multisampleMaskActive (sampleCount rawMask : Nat) : Bool :=
  if sampleCount ≤ 1 then false
  else
    let allBits := if sampleCount ≥ 32 then 0xffffffff else (1 <<< sampleCount) - 1
    (rawMask &&& allBits) != allBits

/-- Cross-vendor `AlphaToCoverage` enable predicate (`ATOC` / `A2M1` / `A2M0`). -/
def alphaToCoverageEnabled (adaptiveTessY pointSize : Nat) : Bool :=
  adaptiveTessY == kFourCcAtoc || adaptiveTessY == kFourCcA2M1 || pointSize == kFourCcA2M1

/-- **Theorem 1 (`F-BACK-1.1`)**: `canonicalizeBlendKey` is strictly idempotent. -/
theorem canonicalize_blend_key_idempotent :
    ∀ k : BlendKey, canonicalizeBlendKey (canonicalizeBlendKey k) = canonicalizeBlendKey k := by
  intro k
  unfold canonicalizeBlendKey
  by_cases hfmt : k.pixelFormat == 0
  · simp [hfmt, emptyBlendKey]
  · cases k.blendEnabled <;> cases hmb : metalPixelFormatIsBlendable k.pixelFormat <;>
      simp [hfmt, hmb]

/-- **Theorem 2 (`F-BACK-1.1`)**: `canonicalizeBlendKey` always yields a 4-bit
    `colorWriteMask < 16` matching Metal `MTLColorWriteMask` (`R|G|B|A`). -/
theorem canonicalize_blend_key_masks_write_mask_4bit :
    ∀ k : BlendKey, (canonicalizeBlendKey k).colorWriteMask < 16 := by
  intro k
  unfold canonicalizeBlendKey
  by_cases hfmt : k.pixelFormat == 0
  · simp [hfmt, emptyBlendKey]
  · cases k.blendEnabled <;> cases metalPixelFormatIsBlendable k.pixelFormat <;>
      simp [hfmt] <;> exact Nat.mod_lt _ (by decide)

/-- **Theorem 3 (`F-BACK-1.1` negative control)**: Pre-fix `canonicalizeBlendAttachmentKey`
    failed to collapse `0xFFFFFFFF` and `0xF` (identical Metal RGBA masks), causing
    unnecessary PSO cache fanout; the fixed `canonicalizeBlendKey` collapses them. -/
theorem buggy_unmasked_write_mask_pso_fanout_refuted :
    let k1 : BlendKey := { emptyBlendKey with pixelFormat := 80, colorWriteMask := 0xf }
    let k2 : BlendKey := { emptyBlendKey with pixelFormat := 80, colorWriteMask := 0xffffffff }
    buggyCanonicalizeBlendKey k1 ≠ buggyCanonicalizeBlendKey k2 ∧
    canonicalizeBlendKey k1 = canonicalizeBlendKey k2 := by
  decide

/-- **Theorem 4 (`F-BACK-1.2`)**: Every key produced by `resolveBlendKey` is
    already in canonical form. -/
theorem resolve_blend_key_already_canonical :
    ∀ fmt bl sep rgbOp aOp sRgb dRgb sA dA wm,
      canonicalizeBlendKey (resolveBlendKey fmt bl sep rgbOp aOp sRgb dRgb sA dA wm) =
        resolveBlendKey fmt bl sep rgbOp aOp sRgb dRgb sA dA wm := by
  intro fmt bl sep rgbOp aOp sRgb dRgb sA dA wm
  unfold resolveBlendKey canonicalizeBlendKey
  by_cases hfmt : fmt == 0
  · simp [hfmt, emptyBlendKey]
  · cases bl <;> cases hmb : metalPixelFormatIsBlendable fmt <;> simp [hfmt, hmb]

/-- **Theorem 5 (`F-BACK-1.2`)**: When `blendEnabled = false`, `resolveBlendKey`
    is completely independent of blend ops, factors, and `separateAlpha`. -/
theorem resolve_blend_key_disabled_ignores_factors_and_ops :
    ∀ fmt sep1 sep2 rgbOp1 aOp1 sRgb1 dRgb1 sA1 dA1 rgbOp2 aOp2 sRgb2 dRgb2 sA2 dA2 wm,
      resolveBlendKey fmt false sep1 rgbOp1 aOp1 sRgb1 dRgb1 sA1 dA1 wm =
      resolveBlendKey fmt false sep2 rgbOp2 aOp2 sRgb2 dRgb2 sA2 dA2 wm := by
  intro fmt sep1 sep2 rgbOp1 aOp1 sRgb1 dRgb1 sA1 dA1 rgbOp2 aOp2 sRgb2 dRgb2 sA2 dA2 wm
  unfold resolveBlendKey
  by_cases hfmt : fmt == 0 <;> simp [hfmt]

/-- **Theorem 6 (`F-BACK-1.2`)**: Under `separateAlpha = true`, `BOTHSRCALPHA (12)`
    on RGB resolves the RGB pair to `(SrcAlpha, InvSrcAlpha)` without corrupting
    independent Alpha factors `(One, Zero)`. -/
theorem resolve_blend_key_separate_alpha_independent_from_rgb :
    let k := resolveBlendKey 80 true true 1 2 12 1 2 1 0xf
    k.srcRgb = 5 ∧ k.dstRgb = 6 ∧ k.srcAlpha = 2 ∧ k.dstAlpha = 1 ∧
    k.rgbOp = 1 ∧ k.alphaOp = 2 := by
  decide

/-- **Theorem 7 (`F-BACK-1.3`)**: `multisampleMaskActive` is always `false` for
    non-MSAA (`sampleCount ≤ 1`) and when all sample bits (`0xffffffff`) are set,
    and `true` for 4x MSAA with a partial mask (`0x5`). -/
theorem multisample_mask_active_exact_bounds :
    (∀ sc mask, sc ≤ 1 → multisampleMaskActive sc mask = false) ∧
    (∀ sc, sc ≤ 32 → multisampleMaskActive sc 0xffffffff = false) ∧
    (multisampleMaskActive 4 0x5 = true) ∧
    (multisampleMaskActive 4 0xf = false) ∧
    (multisampleMaskActive 4 0x1f = false) := by
  refine ⟨?_, ?_, by decide, by decide, by decide⟩
  · intro sc mask hle
    unfold multisampleMaskActive
    simp [hle]
  · intro sc hle
    -- Finite check over all `sc ∈ [0, 32]`.
    have : ∀ s : Fin 33, multisampleMaskActive s.val 0xffffffff = false := by decide
    exact this ⟨sc, by omega⟩

/-- **Theorem 8 (`F-BACK-1.3`)**: `alphaToCoverageEnabled` enables on `ATOC` or
    `A2M1` (either render state) and disables on `0` / `A2M0`. -/
theorem alpha_to_coverage_fourcc_policy_exact :
    alphaToCoverageEnabled kFourCcAtoc 0 = true ∧
    alphaToCoverageEnabled kFourCcA2M1 0 = true ∧
    alphaToCoverageEnabled 0 kFourCcA2M1 = true ∧
    alphaToCoverageEnabled kFourCcA2M0 kFourCcA2M0 = false ∧
    alphaToCoverageEnabled 0 0 = false := by
  decide

/-- **Theorem 9 (`F-BACK-1.2`)**: Non-blendable Apple Silicon formats
    (`A8Unorm=1`, `RG32Float=105`, `RGBA32Float=125`) always force
    `blendEnabled = false` in `resolveBlendKey`, while blendable `R32Float=55`
    and `BGRA8Unorm=80` preserve `blendEnabled = true` (aligned with
    `FormatCapsSemantics.lean`). -/
theorem resolve_blend_key_disables_float32_blend :
    (resolveBlendKey 1 true false 1 1 5 6 5 6 0xf).blendEnabled = false ∧
    (resolveBlendKey 105 true false 1 1 5 6 5 6 0xf).blendEnabled = false ∧
    (resolveBlendKey 125 true false 1 1 5 6 5 6 0xf).blendEnabled = false ∧
    (resolveBlendKey 55 true false 1 1 5 6 5 6 0xf).blendEnabled = true ∧
    (resolveBlendKey 80 true false 1 1 5 6 5 6 0xf).blendEnabled = true := by
  decide

structure LegacyBothBlendPair where
  src : Nat
  dst : Nat
  deriving DecidableEq, Repr

def resolveLegacyBothPair (rawSrc rawDst : Nat) : LegacyBothBlendPair :=
  if rawSrc == 12 then { src := 5, dst := 6 }
  else if rawSrc == 13 then { src := 6, dst := 5 }
  else { src := rawSrc, dst := rawDst }

theorem resolveLegacyBothPair_eq_nat (rawSrc rawDst : Nat) :
    let p := resolveLegacyBothPair rawSrc rawDst
    (p.src, p.dst) = resolveLegacyBothPairNat rawSrc rawDst := by
  unfold resolveLegacyBothPair resolveLegacyBothPairNat
  by_cases h12 : rawSrc == 12
  · simp [h12]
  · by_cases h13 : rawSrc == 13
    · simp [h12, h13]
    · simp [h12, h13]

def resolveBlendKeyStruct (pixelFormat : Nat) (blendEnabled separateAlpha : Bool)
    (rawRgbOp rawAlphaOp rawSrcRgb rawDstRgb rawSrcAlpha rawDstAlpha rawWriteMask : Nat) :
    BlendKey :=
  if pixelFormat == 0 then
    emptyBlendKey
  else if !blendEnabled || !metalPixelFormatIsBlendable pixelFormat then
    { pixelFormat := pixelFormat
      blendEnabled := false
      rgbOp := kBlendOpAdd
      alphaOp := kBlendOpAdd
      srcRgb := kBlendFactorOne
      dstRgb := kBlendFactorZero
      srcAlpha := kBlendFactorOne
      dstAlpha := kBlendFactorZero
      colorWriteMask := rawWriteMask % 16 }
  else
    let rgbPair := resolveLegacyBothPair rawSrcRgb rawDstRgb
    let aOp := if separateAlpha then rawAlphaOp else rawRgbOp
    let alphaPair :=
      if separateAlpha then resolveLegacyBothPair rawSrcAlpha rawDstAlpha
      else rgbPair
    { pixelFormat := pixelFormat
      blendEnabled := true
      rgbOp := rawRgbOp
      alphaOp := aOp
      srcRgb := rgbPair.src
      dstRgb := rgbPair.dst
      srcAlpha := alphaPair.src
      dstAlpha := alphaPair.dst
      colorWriteMask := rawWriteMask % 16 }

theorem resolveBlendKeyStruct_eq (pf : Nat) (be sa : Bool)
    (ro ao sr dr sa' da wm : Nat) :
    resolveBlendKeyStruct pf be sa ro ao sr dr sa' da wm =
      resolveBlendKey pf be sa ro ao sr dr sa' da wm := by
  unfold resolveBlendKeyStruct resolveBlendKey resolveLegacyBothPair resolveLegacyBothPairNat
  split
  · rfl
  · split
    · rfl
    · cases sa <;> by_cases h1 : sr == 12 <;> by_cases h2 : sr == 13 <;>
        by_cases h3 : sa' == 12 <;> by_cases h4 : sa' == 13 <;> simp_all

def canonicalizeBlendKeyFlat
    (pixelFormat : Nat) (blendEnabled : Bool)
    (rgbOp alphaOp srcRgb dstRgb srcAlpha dstAlpha colorWriteMask : Nat) : BlendKey :=
  if pixelFormat == 0 then
    emptyBlendKey
  else if !blendEnabled || !metalPixelFormatIsBlendable pixelFormat then
    { pixelFormat := pixelFormat
      blendEnabled := false
      rgbOp := kBlendOpAdd
      alphaOp := kBlendOpAdd
      srcRgb := kBlendFactorOne
      dstRgb := kBlendFactorZero
      srcAlpha := kBlendFactorOne
      dstAlpha := kBlendFactorZero
      colorWriteMask := colorWriteMask % 16 }
  else
    { pixelFormat := pixelFormat
      blendEnabled := true
      rgbOp := rgbOp
      alphaOp := alphaOp
      srcRgb := srcRgb
      dstRgb := dstRgb
      srcAlpha := srcAlpha
      dstAlpha := dstAlpha
      colorWriteMask := colorWriteMask % 16 }

theorem canonicalizeBlendKeyFlat_eq (k : BlendKey) :
    canonicalizeBlendKeyFlat k.pixelFormat k.blendEnabled k.rgbOp k.alphaOp
      k.srcRgb k.dstRgb k.srcAlpha k.dstAlpha k.colorWriteMask =
      canonicalizeBlendKey k := by
  cases k with
  | mk pf be ro ao sr dr sra dra wm =>
    unfold canonicalizeBlendKeyFlat canonicalizeBlendKey
    dsimp only
    split
    · rfl
    · split
      · rfl
      · cases be
        · simp_all
        · rfl

end Dxmt9Semantics.BlendMrtPso
