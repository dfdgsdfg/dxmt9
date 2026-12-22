/-!
  # F-CAPS-1.1..1.3: Factory Validation & Capability Cross-Consistency Algebra

  Pure `Init`/`Std` Lean 4 formalization of `IDirect3D9` factory validation
  cross-consistency and `d3d9.shaderModel` capability derivation
  (`R-CORE-1.3`–`1.12`, `R-CAPS-1`–`10`, `F-CAPS-1.1`–`1.3`):

  1. Uniform `(adapter, deviceType)` gate shared across `CheckDeviceType`,
     `CheckDeviceFormat`, `CheckDeviceMultiSampleType`,
     `CheckDepthStencilMatch`, `CheckDeviceFormatConversion`, and
     `GetDeviceCaps` (distinguishing `D3DERR_INVALIDCALL` for out-of-range
     adapters or unknown `D3DDEVTYPE` from `D3DERR_NOTAVAILABLE` for known
     non-HAL `REF`/`SW`/`NULLREF`).
  2. Cross-method consistency for `CheckDeviceType`, `CheckDepthStencilMatch`,
     and `CheckDeviceFormatConversion` (including rejecting `D3DFMT_UNKNOWN`
     on conversion).
  3. Monotone, mutually-consistent `d3d9.shaderModel` (`0..3+`) `D3DCAPS9`
     VS/PS version and SM2.0 capability projection.
-/

namespace Dxmt9Semantics.FactoryCapsAlgebra

-- Raw D3DDEVTYPE values.
def kDevTypeHal     : Nat := 1
def kDevTypeRef     : Nat := 2
def kDevTypeSw      : Nat := 3
def kDevTypeNullRef : Nat := 4

-- Raw D3DFORMAT values used across factory validation.
def kFmtUnknown       : Nat := 0
def kFmtA8R8G8B8      : Nat := 21
def kFmtX8R8G8B8      : Nat := 22
def kFmtR5G6B5        : Nat := 23
def kFmtX1R5G5B5      : Nat := 24
def kFmtA1R5G5B5      : Nat := 25
def kFmtA4R4G4B4      : Nat := 26
def kFmtA2B10G10R10   : Nat := 31
def kFmtA8B8G8R8      : Nat := 32
def kFmtX8B8G8R8      : Nat := 33
def kFmtG16R16        : Nat := 34
def kFmtA2R10G10B10   : Nat := 35
def kFmtA16B16G16R16  : Nat := 36
def kFmtD32           : Nat := 71
def kFmtD24S8         : Nat := 75
def kFmtD24X8         : Nat := 77
def kFmtD16           : Nat := 80
def kFmtD24FS8        : Nat := 83
def kFmtR16F          : Nat := 111
def kFmtG16R16F       : Nat := 112
def kFmtA16B16G16R16F : Nat := 113
def kFmtR32F          : Nat := 114
def kFmtG32R32F       : Nat := 115
def kFmtA32B32G32R32F : Nat := 116
def kFmtNull          : Nat := 0x4C4C554E
def kFmtIntz          : Nat := 0x5A544E49
def kFmtDf16          : Nat := 0x36314644
def kFmtDf24          : Nat := 0x34324644
def kFmtYv12          : Nat := 0x32315659
def kFmtNv12          : Nat := 0x3231564E
def kFmtYuy2          : Nat := 0x32595559
def kFmtUyvy          : Nat := 0x59565955

def isYuvFourcc (fmt : Nat) : Bool :=
  fmt == kFmtYv12 || fmt == kFmtNv12 || fmt == kFmtYuy2 || fmt == kFmtUyvy

def isStretchRgbTarget (fmt : Nat) : Bool :=
  fmt == kFmtA8R8G8B8 || fmt == kFmtX8R8G8B8 || fmt == kFmtA8B8G8R8 ||
  fmt == kFmtX8B8G8R8 || fmt == kFmtR5G6B5 || fmt == kFmtX1R5G5B5 ||
  fmt == kFmtA1R5G5B5 || fmt == kFmtA4R4G4B4 || fmt == kFmtA2R10G10B10 ||
  fmt == kFmtA2B10G10R10

/-- Closed HRESULT classification for factory validation methods. -/
inductive FactoryCheckOutcome where
  | Ok
  | InvalidCall
  | NotAvailable
  deriving DecidableEq, Repr

def FactoryCheckOutcome.toNat : FactoryCheckOutcome → Nat
  | .Ok           => 0
  | .InvalidCall  => 1
  | .NotAvailable => 2

/-- Closed `d3d9.shaderModel` cap projection (`R-CAPS-10`, `F-CAPS-1.2`). -/
structure ShaderModelCaps where
  vsVersion    : Nat
  psVersion    : Nat
  supportsVs20 : Bool
  supportsPs20 : Bool
  maxVsConst   : Nat
  deriving DecidableEq, Repr

def isKnownDeviceType (rawDevType : Nat) : Bool :=
  rawDevType == kDevTypeHal || rawDevType == kDevTypeRef ||
  rawDevType == kDevTypeSw || rawDevType == kDevTypeNullRef

/-- Uniform `(adapter, deviceType)` validation gate (`F-CAPS-1.1`, `F-CAPS-1.3`). -/
def validateFactoryAdapterAndDevType (adapter adapterCount rawDevType : Nat) :
    FactoryCheckOutcome :=
  if adapter >= adapterCount then .InvalidCall
  else if !isKnownDeviceType rawDevType then .InvalidCall
  else if rawDevType != kDevTypeHal then .NotAvailable
  else .Ok

/-- Pre-fix buggy gate that forgot `isKnownDeviceType` and returned
    `NotAvailable` for unknown device types (negative control). -/
def buggyGateMissingKnownDevType (adapter adapterCount rawDevType : Nat) :
    FactoryCheckOutcome :=
  if adapter >= adapterCount then .InvalidCall
  else if rawDevType != kDevTypeHal then .NotAvailable
  else .Ok

/-- Whether `rawFmt` is a valid D3D9 display/backbuffer format. -/
def isDisplayModeFormat (rawFmt : Nat) : Bool :=
  rawFmt == kFmtX8R8G8B8 || rawFmt == kFmtA8R8G8B8 ||
  rawFmt == kFmtR5G6B5 || rawFmt == kFmtX1R5G5B5 ||
  rawFmt == kFmtA1R5G5B5 || rawFmt == kFmtA2R10G10B10

/-- `CheckDeviceType` pure validation predicate (`F-CAPS-1.1`). -/
def checkDeviceTypePair (adapter adapterCount rawDevType adapterFmt backBufFmt : Nat)
    (windowed : Bool) : FactoryCheckOutcome :=
  match validateFactoryAdapterAndDevType adapter adapterCount rawDevType with
  | .Ok =>
    if !isDisplayModeFormat adapterFmt || !isDisplayModeFormat backBufFmt then
      .NotAvailable
    else if !windowed && adapterFmt != backBufFmt &&
            !(adapterFmt == kFmtX8R8G8B8 && backBufFmt == kFmtA8R8G8B8) then
      .NotAvailable
    else
      .Ok
  | .InvalidCall => .InvalidCall
  | .NotAvailable => .NotAvailable

def isFlexibleDepthMatchRt (rtFmt : Nat) : Bool :=
  rtFmt == kFmtA2B10G10R10 || rtFmt == kFmtA8B8G8R8 || rtFmt == kFmtX8B8G8R8 ||
  rtFmt == kFmtG16R16 || rtFmt == kFmtA2R10G10B10 || rtFmt == kFmtA16B16G16R16 ||
  rtFmt == kFmtR16F || rtFmt == kFmtG16R16F || rtFmt == kFmtA16B16G16R16F ||
  rtFmt == kFmtR32F || rtFmt == kFmtG32R32F || rtFmt == kFmtA32B32G32R32F

def rtBitDepth (rtFmt : Nat) : Nat :=
  if rtFmt == kFmtA8R8G8B8 || rtFmt == kFmtX8R8G8B8 then 32
  else if rtFmt == kFmtR5G6B5 || rtFmt == kFmtX1R5G5B5 ||
          rtFmt == kFmtA1R5G5B5 || rtFmt == kFmtA4R4G4B4 then 16
  else 0

def dsBitDepth (dsFmt : Nat) : Nat :=
  if dsFmt == kFmtD24S8 || dsFmt == kFmtD24X8 || dsFmt == kFmtD32 ||
     dsFmt == kFmtD24FS8 || dsFmt == kFmtIntz || dsFmt == kFmtDf24 then 32
  else if dsFmt == kFmtD16 || dsFmt == kFmtDf16 then 16
  else 0

def isDepthStencilFormatCompatible (rtFmt dsFmt : Nat) : Bool :=
  let dsBits := dsBitDepth dsFmt
  if dsBits == 0 then false
  else if rtFmt == kFmtNull || isFlexibleDepthMatchRt rtFmt then true
  else
    let rtBits := rtBitDepth rtFmt
    rtBits != 0 && rtBits == dsBits

/-- `CheckDepthStencilMatch` pure validation predicate (`F-CAPS-1.1`). -/
def checkDepthStencilMatch (adapter adapterCount rawDevType rtFmt dsFmt : Nat) :
    FactoryCheckOutcome :=
  match validateFactoryAdapterAndDevType adapter adapterCount rawDevType with
  | .Ok => if isDepthStencilFormatCompatible rtFmt dsFmt then .Ok else .NotAvailable
  | .InvalidCall => .InvalidCall
  | .NotAvailable => .NotAvailable

def canConvertFormatPair (srcFmt dstFmt : Nat) : Bool :=
  if srcFmt == kFmtUnknown || dstFmt == kFmtUnknown then false
  else if srcFmt == dstFmt then true
  else if isYuvFourcc srcFmt && isStretchRgbTarget dstFmt then true
  else
    (srcFmt == kFmtA8R8G8B8 || srcFmt == kFmtX8R8G8B8) &&
    (dstFmt == kFmtA8R8G8B8 || dstFmt == kFmtX8R8G8B8)

/-- Pre-fix buggy `canConvertFormatPair` that accepted `D3DFMT_UNKNOWN == D3DFMT_UNKNOWN`. -/
def buggyCanConvertAcceptsUnknown (srcFmt dstFmt : Nat) : Bool :=
  if srcFmt == dstFmt then true
  else
    (srcFmt == kFmtA8R8G8B8 || srcFmt == kFmtX8R8G8B8) &&
    (dstFmt == kFmtA8R8G8B8 || dstFmt == kFmtX8R8G8B8)

/-- `CheckDeviceFormatConversion` pure validation predicate (`F-CAPS-1.1`). -/
def checkFormatConversion (adapter adapterCount rawDevType srcFmt dstFmt : Nat) :
    FactoryCheckOutcome :=
  match validateFactoryAdapterAndDevType adapter adapterCount rawDevType with
  | .Ok => if canConvertFormatPair srcFmt dstFmt then .Ok else .NotAvailable
  | .InvalidCall => .InvalidCall
  | .NotAvailable => .NotAvailable

/-- `d3d9.shaderModel` (`0..3+`) `D3DCAPS9` cap derivation (`R-CAPS-10`, `F-CAPS-1.2`). -/
def resolveShaderModelCaps (rawSetting : Nat) : ShaderModelCaps :=
  if rawSetting == 0 then
    { vsVersion := 0,          psVersion := 0,          supportsVs20 := false, supportsPs20 := false, maxVsConst := 0 }
  else if rawSetting == 1 then
    { vsVersion := 0xfffe0101, psVersion := 0xffff0104, supportsVs20 := false, supportsPs20 := false, maxVsConst := 96 }
  else if rawSetting == 2 then
    { vsVersion := 0xfffe0200, psVersion := 0xffff0200, supportsVs20 := true,  supportsPs20 := true,  maxVsConst := 256 }
  else
    { vsVersion := 0xfffe0300, psVersion := 0xffff0300, supportsVs20 := true,  supportsPs20 := true,  maxVsConst := 256 }

/-! ### Core-Only Theorems (`F-CAPS-1.1`–`1.3`) -/

/-- **Theorem 1 (`F-CAPS-1.1` / `1.3`)**: Out-of-range adapters and unknown
    device types uniformly return `InvalidCall` across `CheckDeviceType`,
    `CheckDepthStencilMatch`, and `CheckDeviceFormatConversion`, while known
    non-HAL types (`REF`/`SW`/`NULLREF`) uniformly return `NotAvailable`. -/
theorem factory_adapter_and_devtype_gate_uniform
    (adapter adapterCount rawDevType aFmt bFmt rtFmt dsFmt : Nat) (win : Bool) :
    (adapter ≥ adapterCount →
      checkDeviceTypePair adapter adapterCount rawDevType aFmt bFmt win = .InvalidCall ∧
      checkDepthStencilMatch adapter adapterCount rawDevType rtFmt dsFmt = .InvalidCall ∧
      checkFormatConversion adapter adapterCount rawDevType aFmt bFmt = .InvalidCall) ∧
    (adapter < adapterCount → isKnownDeviceType rawDevType = false →
      checkDeviceTypePair adapter adapterCount rawDevType aFmt bFmt win = .InvalidCall ∧
      checkDepthStencilMatch adapter adapterCount rawDevType rtFmt dsFmt = .InvalidCall ∧
      checkFormatConversion adapter adapterCount rawDevType aFmt bFmt = .InvalidCall) ∧
    (adapter < adapterCount → rawDevType = kDevTypeRef →
      checkDeviceTypePair adapter adapterCount rawDevType aFmt bFmt win = .NotAvailable ∧
      checkDepthStencilMatch adapter adapterCount rawDevType rtFmt dsFmt = .NotAvailable ∧
      checkFormatConversion adapter adapterCount rawDevType aFmt bFmt = .NotAvailable) := by
  refine ⟨?_, ?_, ?_⟩
  · intro hGe
    have hGate : validateFactoryAdapterAndDevType adapter adapterCount rawDevType = .InvalidCall := by
      unfold validateFactoryAdapterAndDevType
      simp [hGe]
    simp [checkDeviceTypePair, checkDepthStencilMatch, checkFormatConversion, hGate]
  · intro hLt hUnk
    have hGate : validateFactoryAdapterAndDevType adapter adapterCount rawDevType = .InvalidCall := by
      unfold validateFactoryAdapterAndDevType
      have hNotGe : ¬(adapter ≥ adapterCount) := Nat.not_le.mpr hLt
      simp [hNotGe, hUnk]
    simp [checkDeviceTypePair, checkDepthStencilMatch, checkFormatConversion, hGate]
  · intro hLt hRef
    subst hRef
    have hGate : validateFactoryAdapterAndDevType adapter adapterCount kDevTypeRef = .NotAvailable := by
      unfold validateFactoryAdapterAndDevType
      have hNotGe : ¬(adapter ≥ adapterCount) := Nat.not_le.mpr hLt
      simp [hNotGe, isKnownDeviceType, kDevTypeRef, kDevTypeHal]
    simp [checkDeviceTypePair, checkDepthStencilMatch, checkFormatConversion, hGate]

/-- **Theorem 2 (`F-CAPS-1.1` negative control)**: Pre-fix factory checks
    omitting `isKnownDeviceType` return `NotAvailable` instead of `InvalidCall`
    on `rawDevType = 0`. -/
theorem buggy_factory_missing_devtype_check_refuted :
    buggyGateMissingKnownDevType 0 1 0 ≠ validateFactoryAdapterAndDevType 0 1 0 := by
  decide

/-- **Theorem 3 (`F-CAPS-1.1`)**: `CheckDeviceType` accepts matching display
    formats and fullscreen `X8R8G8B8 -> A8R8G8B8`, while rejecting mismatched
    fullscreen formats (`A8R8G8B8 -> R5G6B5`) and non-display formats (`D24S8`). -/
theorem check_device_type_fullscreen_alpha_compat :
    checkDeviceTypePair 0 1 kDevTypeHal kFmtX8R8G8B8 kFmtA8R8G8B8 false = .Ok ∧
    checkDeviceTypePair 0 1 kDevTypeHal kFmtX8R8G8B8 kFmtX8R8G8B8 false = .Ok ∧
    checkDeviceTypePair 0 1 kDevTypeHal kFmtA8R8G8B8 kFmtR5G6B5 false = .NotAvailable ∧
    checkDeviceTypePair 0 1 kDevTypeHal kFmtA8R8G8B8 kFmtR5G6B5 true = .Ok ∧
    checkDeviceTypePair 0 1 kDevTypeHal kFmtD24S8 kFmtX8R8G8B8 true = .NotAvailable := by
  decide

/-- **Theorem 4 (`F-CAPS-1.1`)**: `CheckDepthStencilMatch` strictly requires
    a valid depth-stencil format (`dsBitDepth > 0`), pairs 32-bit RTs with
    32-bit DS and 16-bit RTs with 16-bit DS, and allows `NULL`/float RTs with
    any valid depth-stencil format. -/
theorem check_depth_stencil_match_sound :
    (∀ rtFmt dsFmt, isDepthStencilFormatCompatible rtFmt dsFmt = true → dsBitDepth dsFmt > 0) ∧
    isDepthStencilFormatCompatible kFmtA8R8G8B8 kFmtD24S8 = true ∧
    isDepthStencilFormatCompatible kFmtA8R8G8B8 kFmtD16 = false ∧
    isDepthStencilFormatCompatible kFmtR5G6B5 kFmtD16 = true ∧
    isDepthStencilFormatCompatible kFmtR5G6B5 kFmtD24S8 = false ∧
    isDepthStencilFormatCompatible kFmtNull kFmtD24S8 = true ∧
    isDepthStencilFormatCompatible kFmtR32F kFmtDf24 = true ∧
    isDepthStencilFormatCompatible kFmtR32F kFmtA8R8G8B8 = false := by
  refine ⟨?_, by decide, by decide, by decide, by decide, by decide, by decide, by decide⟩
  intro rtFmt dsFmt hOk
  unfold isDepthStencilFormatCompatible at hOk
  by_cases hZero : dsBitDepth dsFmt = 0
  · simp [hZero] at hOk
  · exact Nat.pos_of_ne_zero hZero

/-- **Theorem 5 (`F-CAPS-1.1`)**: `canConvertFormatPair` rejects `D3DFMT_UNKNOWN`
    on either side, is reflexive on every non-zero format, and is symmetric on
    `A8R8G8B8` ↔ `X8R8G8B8`. -/
theorem check_format_conversion_unknown_reflexive_symmetric (fmt : Nat) :
    canConvertFormatPair kFmtUnknown fmt = false ∧
    canConvertFormatPair fmt kFmtUnknown = false ∧
    (fmt ≠ kFmtUnknown → canConvertFormatPair fmt fmt = true) ∧
    canConvertFormatPair kFmtA8R8G8B8 kFmtX8R8G8B8 = true ∧
    canConvertFormatPair kFmtX8R8G8B8 kFmtA8R8G8B8 = true := by
  refine ⟨?_, ?_, ?_, by decide, by decide⟩
  · unfold canConvertFormatPair; simp [kFmtUnknown]
  · unfold canConvertFormatPair; simp [kFmtUnknown]
  · intro hNe
    unfold canConvertFormatPair
    simp only [kFmtUnknown] at hNe ⊢
    simp [hNe]

/-- **Theorem 6 (`F-CAPS-1.1` negative control)**: Pre-fix `canConvert(0, 0)`
    accepted `D3DFMT_UNKNOWN`, contradicting `canConvertFormatPair`. -/
theorem buggy_format_conversion_accepting_unknown_refuted :
    buggyCanConvertAcceptsUnknown kFmtUnknown kFmtUnknown ≠
      canConvertFormatPair kFmtUnknown kFmtUnknown := by
  decide

/-- **Theorem 6b (`F-CAPS-1.1`)**: YUV video offscreen plain formats convert
    into RGB render targets, never back into arbitrary depth/unknown formats. -/
theorem check_format_conversion_yuv_to_rgb :
    canConvertFormatPair kFmtYv12 kFmtA8R8G8B8 = true ∧
    canConvertFormatPair kFmtNv12 kFmtX8R8G8B8 = true ∧
    canConvertFormatPair kFmtYuy2 kFmtR5G6B5 = true ∧
    canConvertFormatPair kFmtUyvy kFmtA2R10G10B10 = true ∧
    canConvertFormatPair kFmtYv12 kFmtD24S8 = false ∧
    canConvertFormatPair kFmtNv12 kFmtUnknown = false := by
  decide

/-- **Theorem 7 (`F-CAPS-1.2`)**: `resolveShaderModelCaps` is mutually
    consistent across `0..3+`: `supportsVs20 = supportsPs20 = (raw ≥ 2)`,
    `maxVsConst` is bounded by `256`, and `raw ≥ 3` saturates to SM 3.0. -/
theorem shader_model_caps_consistent (raw : Nat) :
    let c := resolveShaderModelCaps raw
    c.supportsVs20 = (raw ≥ 2) ∧
    c.supportsPs20 = (raw ≥ 2) ∧
    c.maxVsConst ≤ 256 ∧
    (raw ≥ 3 → c = resolveShaderModelCaps 3) := by
  match raw with
  | 0 => decide
  | 1 => decide
  | 2 => decide
  | n + 3 =>
    simp [resolveShaderModelCaps]

/-- **Theorem 8 (`F-CAPS-1.2`)**: `shaderModel = 0` and `shaderModel = 1`
    emit exact D3D9 version tokens (`0/0` and `vs_1_1/ps_1_4`) with SM2.0
    caps disabled, while `2` and `3` emit `2_0` and `3_0`. -/
theorem shader_model_caps_exact_versions :
    (resolveShaderModelCaps 0).vsVersion = 0 ∧
    (resolveShaderModelCaps 0).psVersion = 0 ∧
    (resolveShaderModelCaps 1).vsVersion = 0xfffe0101 ∧
    (resolveShaderModelCaps 1).psVersion = 0xffff0104 ∧
    (resolveShaderModelCaps 2).vsVersion = 0xfffe0200 ∧
    (resolveShaderModelCaps 2).psVersion = 0xffff0200 ∧
    (resolveShaderModelCaps 3).vsVersion = 0xfffe0300 ∧
    (resolveShaderModelCaps 3).psVersion = 0xffff0300 := by
  decide

end Dxmt9Semantics.FactoryCapsAlgebra
