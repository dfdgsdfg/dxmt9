import Dxmt9Semantics.StateFormatSemantics

/-!
# D3D9 Format Capabilities, `CheckDeviceFormat` & MSAA Soundness (`R-VERIF-35`)

Cross-layer formalization unifying:
- PE `Factory::CheckDeviceFormat` (`src/d3d9/pe/d3d9_pe_factory.cpp`),
- Core `formatSupportsUsage` & `Factory::checkDeviceMultiSampleType` (`src/d3d9/core/core_format.cpp`,
  `core_factory.cpp`), and
- Metal `toMetalPixelFormat` / `formatHasDepthAspect` (`StateFormatSemantics.lean`).

Proves:
- **R-VERIF-35.1**: Every format passing `UsageRenderTarget` is non-depth, non-compressed,
  and maps to a valid Metal color format (or `NullRt` sentinel); every format passing
  `UsageDepthStencil` maps to a valid Metal depth format with `formatHasDepthAspect = true`.
- **R-VERIF-35.2**: `UsageAutoGenMipmap` rejects depth-stencil, compressed, 32-bit float
  (`R32F`/`G32R32F`/`A32B32G32R32F`), `NullRt` (fixing the pre-fix bug where `NullRt`
  passed AutoGenMipmap!), and `Unknown`-backend formats; `UsageQueryPostPixelShaderBlending`
  rejects `G32R32F`, `A32B32G32R32F`, and `NullRt`.
- **R-VERIF-35.3**: `DF16`/`DF24` vendor policy (`supportDFFormats && !isNvidia`),
  depth-as-texture policy (`D3DRTYPE_TEXTURE + D3DUSAGE_DEPTHSTENCIL`), `AUTOGEN` PE
  usage/rtype gate, and `CheckDeviceMultiSampleType` soundness.
-/

namespace Dxmt9Semantics.FormatCaps

open Dxmt9Semantics.StateFormat

-- ============================================================================
-- 1. Extended Core Format Enum & Capability Descriptor
-- ============================================================================

/-- Complete core format catalog covering all 40 Metal-backed `D3dFormat`s plus
    non-Metal/sentinel/unsupported formats (`R8G8B8`, `A8P8`, `P8`, `CxV8U8`,
    `D15S1`, `D24X4S4`, `S8_LOCKABLE`, `NullRt`, `Atoc`, `Resz`, `Nvdb`, `Rawz`,
    `INDEX16`, `INDEX32`, `Unknown`). -/
inductive CoreFormat where
  | metal (f : D3dFormat)
  | dxt2 | dxt4 | bc4 | bc5 | d32Lockable | d16Lockable
  | r8g8b8 | a8p8 | p8 | d15s1 | d24x4s4 | s8Lockable
  | resz | nullRt | atoc | nvdb | rawz | index16 | index32 | unknown
  deriving DecidableEq, Repr

/-- Map every supported `CoreFormat` with a real Metal pixel format to its canonical
    `D3dFormat` witness in `StateFormatSemantics.lean`. -/
def coreFormatToMetalWitness : CoreFormat → Option D3dFormat
  | .metal f => some f
  | .dxt2 => some .dxt3
  | .dxt4 => some .dxt5
  | .bc4 => some .ati1
  | .bc5 => some .ati2
  | .d32Lockable => some .d32f
  | .d16Lockable => some .d16
  | _ => none

inductive SupportClass where
  | unsupported
  | required
  | optional
  deriving DecidableEq, Repr

structure FormatCapsEntry where
  support : SupportClass
  hasBackend : Bool
  renderTarget : Bool
  depthStencil : Bool
  compressed : Bool
  autoGenMipmap : Bool
  postPsBlend : Bool
  deriving DecidableEq, Repr

def lookupFormatCaps : CoreFormat → FormatCapsEntry
  -- Unsupported formats
  | .r8g8b8 | .a8p8 | .p8 | .d15s1 | .d24x4s4 | .s8Lockable
  | .resz | .nvdb | .rawz | .unknown =>
    { support := .unsupported, hasBackend := false, renderTarget := false,
      depthStencil := false, compressed := false, autoGenMipmap := false, postPsBlend := false }
  -- Color render targets supporting AutoGenMipmap & PostPSBlend
  | .metal .a8r8g8b8 | .metal .x8r8g8b8 | .metal .a8b8g8r8 | .metal .x8b8g8r8
  | .metal .r5g6b5 | .metal .a1r5g5b5 | .metal .x1r5g5b5 | .metal .a4r4g4b4
  | .metal .a16b16g16r16f | .metal .g16r16f | .metal .r16f
  | .metal .a16b16g16r16 | .metal .q16w16v16u16 | .metal .g16r16
  | .metal .a2r10g10b10 | .metal .v8u8 | .metal .q8w8v8u8 | .metal .v16u16 =>
    { support := .required, hasBackend := true, renderTarget := true,
      depthStencil := false, compressed := false, autoGenMipmap := true, postPsBlend := true }
  -- A8Unorm is filter-only on Metal (not color-renderable, not blendable, no blit mipgen; A7-P1-M2)
  | .metal .a8 =>
    { support := .required, hasBackend := true, renderTarget := false,
      depthStencil := false, compressed := false, autoGenMipmap := false, postPsBlend := false }
  | .metal .a2b10g10r10 =>
    { support := .optional, hasBackend := true, renderTarget := true,
      depthStencil := false, compressed := false, autoGenMipmap := true, postPsBlend := true }
  -- 32-bit float RTs: no AutoGenMipmap; R32F blends, G32R32F/A32B32G32R32F do not
  | .metal .r32f =>
    { support := .required, hasBackend := true, renderTarget := true,
      depthStencil := false, compressed := false, autoGenMipmap := false, postPsBlend := true }
  | .metal .g32r32f | .metal .a32b32g32r32f =>
    { support := .required, hasBackend := true, renderTarget := true,
      depthStencil := false, compressed := false, autoGenMipmap := false, postPsBlend := false }
  -- Non-RT sampleable color & legacy bump/luminance formats
  | .metal .l8 | .metal .l16 | .metal .a8l8 | .metal .a4l4
  | .metal .l6v5u5 | .metal .x8l8v8u8 | .metal .cxv8u8 =>
    { support := .required, hasBackend := true, renderTarget := false,
      depthStencil := false, compressed := false, autoGenMipmap := true, postPsBlend := false }
  | .metal .x4r4g4b4 =>
    { support := .optional, hasBackend := true, renderTarget := false,
      depthStencil := false, compressed := false, autoGenMipmap := true, postPsBlend := false }
  -- Compressed BCn formats
  | .metal .dxt1 | .metal .dxt3 | .metal .dxt5 | .metal .ati1 | .metal .ati2
  | .dxt2 | .dxt4 | .bc4 | .bc5 =>
    { support := .required, hasBackend := true, renderTarget := false,
      depthStencil := false, compressed := true, autoGenMipmap := false, postPsBlend := false }
  -- Depth-stencil formats
  | .metal .d24s8 | .metal .d24x8 | .metal .d16 | .metal .d32 | .metal .d32f
  | .d32Lockable | .d16Lockable =>
    { support := .required, hasBackend := true, renderTarget := false,
      depthStencil := true, compressed := false, autoGenMipmap := false, postPsBlend := false }
  | .metal .d24fs8 | .metal .intz | .metal .df16 | .metal .df24 =>
    { support := .optional, hasBackend := true, renderTarget := false,
      depthStencil := true, compressed := false, autoGenMipmap := false, postPsBlend := false }
  -- Vendor / buffer sentinels
  | .nullRt =>
    -- NULL render target: renderTarget=true, NOT a filterable texture pyramid or blendable RT!
    { support := .optional, hasBackend := false, renderTarget := true,
      depthStencil := false, compressed := false, autoGenMipmap := false, postPsBlend := false }
  | .atoc =>
    { support := .optional, hasBackend := false, renderTarget := false,
      depthStencil := false, compressed := false, autoGenMipmap := false, postPsBlend := false }
  | .index16 | .index32 =>
    { support := .required, hasBackend := false, renderTarget := false,
      depthStencil := false, compressed := false, autoGenMipmap := false, postPsBlend := false }

-- ============================================================================
-- 2. Usage Flags, Device Limits & Policy Evaluators (`R-VERIF-35.1`–`35.3`)
-- ============================================================================

structure CapLimits where
  supportsBgr10A2 : Bool
  supportsDepth32FloatStencil8 : Bool
  supportsSampleCount2 : Bool
  supportsSampleCount4 : Bool
  supportsSampleCount8 : Bool
  supportDFFormats : Bool
  isNvidiaVendor : Bool
  deriving DecidableEq, Repr

structure UsageQuery where
  renderTarget : Bool
  depthStencil : Bool
  autoGenMipmap : Bool
  postPsBlend : Bool
  deriving DecidableEq, Repr

/-- Unified `formatSupportsUsage` predicate (`core_format.cpp` + `core_factory.cpp`). -/
def formatSupportsUsage (f : CoreFormat) (u : UsageQuery) (lim : CapLimits) : Bool :=
  let c := lookupFormatCaps f
  if c.support == .unsupported then false
  else if f == .metal .a2b10g10r10 && !lim.supportsBgr10A2 then false
  else if f == .metal .d24fs8 && !lim.supportsDepth32FloatStencil8 then false
  else if (f == .metal .df16 || f == .metal .df24) && (!lim.supportDFFormats || lim.isNvidiaVendor) then false
  else if u.autoGenMipmap && !c.autoGenMipmap then false
  else if u.renderTarget && !c.renderTarget then false
  else if u.depthStencil && !c.depthStencil then false
  else if u.postPsBlend && !c.postPsBlend then false
  else true

/-- PE `CheckDeviceFormat` gate for `D3DRTYPE_TEXTURE (3)` + `D3DUSAGE_DEPTHSTENCIL`. -/
def isDepthAsTextureAllowed (d3dFmt : Nat) : Bool :=
  !(d3dFmt == 71 || d3dFmt == 73 || d3dFmt == 79 || d3dFmt == 82 || d3dFmt == 70 || d3dFmt == 84)

/-- PE `CheckDeviceFormat` gate for `D3DUSAGE_AUTOGENMIPMAP`.
    `D3DRTYPE_TEXTURE = 3`, `D3DRTYPE_CUBETEXTURE = 5`. -/
def isAutogenQueryAllowed (usageDynamic : Bool) (rtype : Nat) : Bool :=
  !usageDynamic && (rtype == 3 || rtype == 5)

/-- `CheckDeviceMultiSampleType` predicate (`core_factory.cpp`). -/
def msaaSupportedForFormat (f : CoreFormat) (sampleCount : Nat) (lim : CapLimits) : Bool :=
  if sampleCount <= 1 then true
  else
    let countOk :=
      match sampleCount with
      | 2 => lim.supportsSampleCount2
      | 4 => lim.supportsSampleCount4
      | 8 => lim.supportsSampleCount8
      | _ => false
    let noUsage : UsageQuery :=
      { renderTarget := false, depthStencil := false, autoGenMipmap := false, postPsBlend := false }
    countOk &&
      (formatSupportsUsage f { noUsage with renderTarget := true } lim ||
       formatSupportsUsage f { noUsage with depthStencil := true } lim)

-- ============================================================================
-- 3. Proved Theorems (`R-VERIF-35.1`–`35.3`)
-- ============================================================================

/-- **R-VERIF-35.1 (1)**: Every format accepted for `UsageRenderTarget` is either `NullRt`
    or backed by a valid non-depth Metal color format in `StateFormatSemantics`. -/
theorem check_format_rt_implies_valid_metal_color (f : CoreFormat) (u : UsageQuery) (lim : CapLimits)
    (hRt : u.renderTarget = true)
    (hOk : formatSupportsUsage f u lim = true) :
    f = .nullRt ∨
    (∃ w, coreFormatToMetalWitness f = some w ∧ formatHasDepthAspect w = false) := by
  have hCap : (lookupFormatCaps f).renderTarget = true := by
    unfold formatSupportsUsage at hOk
    cases h : (lookupFormatCaps f).renderTarget
    · simp [h, hRt] at hOk
    · rfl
  cases f with
  | metal mf =>
    cases mf <;>
      first | (right; exact ⟨_, rfl, rfl⟩) | (simp [lookupFormatCaps] at hCap)
  | _ =>
    first | (left; rfl) | (simp [lookupFormatCaps] at hCap)

/-- **R-VERIF-35.1 (2)**: Every format accepted for `UsageDepthStencil` maps to a Metal
    format with `formatHasDepthAspect = true`! -/
theorem check_format_ds_implies_metal_depth_aspect (f : CoreFormat) (u : UsageQuery) (lim : CapLimits)
    (hDs : u.depthStencil = true)
    (hOk : formatSupportsUsage f u lim = true) :
    ∃ w, coreFormatToMetalWitness f = some w ∧ formatHasDepthAspect w = true := by
  have hCap : (lookupFormatCaps f).depthStencil = true := by
    unfold formatSupportsUsage at hOk
    cases h : (lookupFormatCaps f).depthStencil
    · simp [h, hDs] at hOk
    · rfl
  cases f with
  | metal mf =>
    cases mf <;>
      first | exact ⟨_, rfl, rfl⟩ | (simp [lookupFormatCaps] at hCap)
  | _ =>
    first | exact ⟨_, rfl, rfl⟩ | (simp [lookupFormatCaps] at hCap)

/-- **R-VERIF-35.2 (1)**: `UsageAutoGenMipmap` ALWAYS rejects depth-stencil, compressed,
    32-bit float (`R32F`/`G32R32F`/`A32B32G32R32F`), `NullRt` (fixing the pre-fix bug!),
    and `Unknown`-backend formats. -/
theorem check_format_autogen_excludes_ds_compressed_f32_null (f : CoreFormat) (u : UsageQuery)
    (lim : CapLimits) (hAg : u.autoGenMipmap = true)
    (hOk : formatSupportsUsage f u lim = true) :
    (lookupFormatCaps f).depthStencil = false ∧
    (lookupFormatCaps f).compressed = false ∧
    (lookupFormatCaps f).hasBackend = true ∧
    f ≠ .nullRt ∧
    f ≠ .metal .r32f ∧ f ≠ .metal .g32r32f ∧ f ≠ .metal .a32b32g32r32f := by
  have hCap : (lookupFormatCaps f).autoGenMipmap = true := by
    unfold formatSupportsUsage at hOk
    cases h : (lookupFormatCaps f).autoGenMipmap
    · simp [h, hAg] at hOk
    · rfl
  cases f with
  | metal mf => cases mf <;> simp [lookupFormatCaps] at hCap ⊢
  | _ => simp [lookupFormatCaps] at hCap ⊢

/-- **R-VERIF-35.2 (2)**: `UsageQueryPostPixelShaderBlending` requires a real blendable
    color RT and excludes `G32R32F`, `A32B32G32R32F`, and `NullRt`. -/
theorem check_format_post_ps_blend_excludes_g32_a32_null (f : CoreFormat) (u : UsageQuery)
    (lim : CapLimits) (hBl : u.postPsBlend = true)
    (hOk : formatSupportsUsage f u lim = true) :
    (lookupFormatCaps f).renderTarget = true ∧
    (lookupFormatCaps f).hasBackend = true ∧
    f ≠ .nullRt ∧ f ≠ .metal .g32r32f ∧ f ≠ .metal .a32b32g32r32f := by
  have hCap : (lookupFormatCaps f).postPsBlend = true := by
    unfold formatSupportsUsage at hOk
    cases h : (lookupFormatCaps f).postPsBlend
    · simp [h, hBl] at hOk
    · rfl
  cases f with
  | metal mf => cases mf <;> simp [lookupFormatCaps] at hCap ⊢
  | _ => simp [lookupFormatCaps] at hCap ⊢

/-- **R-VERIF-35.2 (3)**: All unsupported formats return `false` for EVERY usage query
    and device capability profile. -/
theorem check_format_unsupported_always_rejected (f : CoreFormat) (u : UsageQuery) (lim : CapLimits)
    (hUnsup : (lookupFormatCaps f).support = .unsupported) :
    formatSupportsUsage f u lim = false := by
  unfold formatSupportsUsage
  simp [hUnsup]

/-- **R-VERIF-35.3 (1)**: `DF16`/`DF24` are rejected whenever `!supportDFFormats` OR
    `isNvidiaVendor = true`, and accepted for `UsageDepthStencil` when `supportDFFormats ∧ !isNvidiaVendor`. -/
theorem check_format_df_nvidia_policy_exact (lim : CapLimits) :
    let dsOnly : UsageQuery :=
      { renderTarget := false, depthStencil := true, autoGenMipmap := false, postPsBlend := false }
    formatSupportsUsage (.metal .df16) dsOnly lim = (lim.supportDFFormats && !lim.isNvidiaVendor) ∧
    formatSupportsUsage (.metal .df24) dsOnly lim = (lim.supportDFFormats && !lim.isNvidiaVendor) := by
  cases lim
  simp [formatSupportsUsage, lookupFormatCaps]

/-- **R-VERIF-35.3 (2)**: PE `CheckDeviceFormat` depth-as-texture and `AUTOGEN` policies
    match D3D9/Wine contracts exactly. -/
theorem check_format_depth_as_texture_and_autogen_policy :
    -- Lockable/D32 depth formats rejected as texture, hardware shadow formats allowed
    isDepthAsTextureAllowed 71 = false ∧
    isDepthAsTextureAllowed 70 = false ∧
    isDepthAsTextureAllowed 82 = false ∧
    isDepthAsTextureAllowed 84 = false ∧
    isDepthAsTextureAllowed 75 = true ∧
    isDepthAsTextureAllowed 77 = true ∧
    isDepthAsTextureAllowed 80 = true ∧
    isDepthAsTextureAllowed 83 = true ∧
    -- AUTOGEN allows static Texture (3) / Cube (5) only, rejects Dynamic & Surface (1) / Volume (4)
    isAutogenQueryAllowed false 3 = true ∧
    isAutogenQueryAllowed false 5 = true ∧
    isAutogenQueryAllowed true 3 = false ∧
    isAutogenQueryAllowed false 1 = false ∧
    isAutogenQueryAllowed false 4 = false := by
  decide

/-- **R-VERIF-35.3 (3)**: Multi-sample support (`sampleCount > 1`) requires BOTH a
    supported sample count (`∈ {2, 4, 8}`) AND RT or DS format support. -/
theorem check_msaa_requires_rt_or_ds_and_supported_count (f : CoreFormat) (sc : Nat)
    (lim : CapLimits) (hGt : sc > 1)
    (hOk : msaaSupportedForFormat f sc lim = true) :
    (sc = 2 ∨ sc = 4 ∨ sc = 8) ∧
    ((lookupFormatCaps f).renderTarget = true ∨ (lookupFormatCaps f).depthStencil = true) := by
  unfold msaaSupportedForFormat at hOk
  have hLe : ¬(sc ≤ 1) := by omega
  simp only [hLe, ↓reduceIte, Bool.and_eq_true, Bool.or_eq_true] at hOk
  obtain ⟨hCnt, hFmt⟩ := hOk
  constructor
  · match sc with
    | 2 => exact Or.inl rfl
    | 4 => exact Or.inr (Or.inl rfl)
    | 8 => exact Or.inr (Or.inr rfl)
    | 0 | 1 | 3 | 5 | 6 | 7 | _ + 9 => simp at hCnt
  · rcases hFmt with hRt | hDs
    · left
      unfold formatSupportsUsage at hRt
      cases hC : (lookupFormatCaps f).renderTarget
      · simp [hC] at hRt
      · rfl
    · right
      unfold formatSupportsUsage at hDs
      cases hC : (lookupFormatCaps f).depthStencil
      · simp [hC] at hDs
      · rfl

end Dxmt9Semantics.FormatCaps
