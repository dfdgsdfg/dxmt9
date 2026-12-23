---
type: "Spec Requirements"
title: "Capability Requirements (D3DCAPS9)"
description: "D3D9 / Caps requirements and compatibility contracts."
tags: [specs, d3d9, caps, requirements]
---

# Capability Requirements (D3DCAPS9)

This document defines the normative `D3DCAPS9` contract for
`IDirect3D9::GetDeviceCaps()` and `IDirect3DDevice9::GetDeviceCaps()`.
The reported values must remain consistent with `CheckDeviceFormat()`,
`CheckDeviceType()`, `CheckDeviceMultiSampleType()`, and
`CheckDeviceFormatConversion()`.

## Required Contract

**R-CAPS-1** Every feature advertised in `D3DCAPS9` must be implementable by the
backend on the target Metal device. dxmt9 must not advertise capabilities it cannot
satisfy.

**R-CAPS-2** `CheckDeviceFormat(format, usage)` must return `D3D_OK` if and only if
the format is classified as Required or Optional (and confirmed available) in
`specs/d3d9/formats/requirements.md` for the given usage.

**R-CAPS-3** `MaxTextureWidth` / `MaxTextureHeight` must be the lesser of 16384 and
the value returned by `[MTLDevice maxTextureSize]` at device init time.

**R-CAPS-4** If a Metal device does not support `MTLPixelFormatDepth24Unorm_Stencil8`
(query `[device isDepth24Stencil8PixelFormatSupported]`), the caps must still report
`D3DFMT_D24S8` as available (it is remapped to `Depth32Float_Stencil8`), but
`DepthBias` in render state must report accurate behavior for 32-bit float depth.

**R-CAPS-5** `NumSimultaneousRTs` must not exceed `[MTLDevice maxColorRenderTargets]`
if that value is less than 4 (not expected on any supported Mac).

**R-CAPS-6** `CheckDeviceFormatConversion()` must be consistent with the reported
format table, but identical source and destination formats are always accepted
with `D3D_OK` after adapter/device-type validation. Unsupported well-formed
conversions return `D3DERR_NOTAVAILABLE`; they must not be reported as supported
only because both individual formats are renderable or texturable.

**R-CAPS-7** `CheckDeviceMultiSampleType()` must combine caps consistency with
Windows D3D9-compatible front-end validation, using Wine D3D9 tests as the
behavioural oracle. `D3DMULTISAMPLE_NONE` reports exactly one quality level.
Invalid multisample enum values return `D3DERR_INVALIDCALL`; unsupported but
well-formed sample counts return `D3DERR_NOTAVAILABLE` and handle
`pQualityLevels` according to Wine-test-observed behaviour. Caps must not
advertise a sample count that the backend cannot allocate for the requested
format/windowed combination.

**R-CAPS-8** `D3DPRASTERCAPS_DITHER` must remain clear while
`D3DRS_DITHERENABLE` is accepted only as shadow state. The capability bit may be
advertised only after the render backend implements observable output
dithering.

**R-CAPS-9** `CursorCaps` advertises `D3DCURSORCAPS_COLOR` (`0x00000001`)
because `SetCursorProperties()`, `SetCursorPosition()`, and `ShowCursor()`
materialize and drive a Win32 color `HCURSOR` via `CreateIconIndirect()`,
`SetCursor()`, and `SetCursorPos()` when the source surface is lockable.
A failed surface lock or unlock propagates its HRESULT. If the cursor cannot
be created, the call returns `D3DERR_INVALIDCALL`. A failed installation
preserves the previous cursor and its visibility, including the initial
state with no cursor. `D3DCURSORCAPS_LOWRES` must remain clear.

**R-CAPS-10** *(Configurable shader model cap.)* When configured via
`d3d9.shaderModel` (integer `0..3`, default `3`, resolved per `R-CFG-1.2`),
`D3DCAPS9::VertexShaderVersion` and `PixelShaderVersion` must be capped to the
selected shader model (`0` disables shaders, `1` caps to `1_1`/`1_4`, `2` caps
to `2_0`, `3` preserves `3_0`) while keeping `R-CAPS-1` consistency intact.

---

## Formal Verification Contracts (`R-VERIF-35`, `F-CAPS-1`)

Relocated from `specs/verification/semantic-proofs/` per `R-VERIF-41.1` (legacy
IDs preserved unchanged).

Traceability: `formal/lean/Dxmt9Semantics/FormatCapsSemantics.lean`,
`src/d3d9/wire/generated/d3d9_format_layout_tables.generated.hpp`,
`src/d3d9/core/core_format.cpp`,
`src/d3d9/pe/d3d9_pe_factory.cpp`.

- **R-VERIF-35.1 (Cross-layer RT/DS capability vs Metal pixel format soundness)**:
  Every format passing `UsageRenderTarget` MUST be `NullRt` or map to a valid
  non-depth Metal color format; every format passing `UsageDepthStencil` MUST
  map to a Metal format with `formatHasDepthAspect = true`
  (`check_format_rt_implies_valid_metal_color`,
  `check_format_ds_implies_metal_depth_aspect`).
- **R-VERIF-35.2 (`AutoGenMipmap`, `PostPixelShaderBlending` & unsupported format invariants)**:
  `UsageAutoGenMipmap` MUST reject depth-stencil, compressed, 32-bit float
  (`R32F`/`G32R32F`/`A32B32G32R32F`), `NullRt`, and `Unknown`-backend formats;
  `UsageQueryPostPixelShaderBlending` MUST reject `G32R32F`, `A32B32G32R32F`, and
  `NullRt`; unsupported formats MUST always fail
  (`check_format_autogen_excludes_ds_compressed_f32_null`,
  `check_format_post_ps_blend_excludes_g32_a32_null`,
  `check_format_unsupported_always_rejected`).
- **R-VERIF-35.3 (Vendor DF16/DF24, depth-as-texture, AUTOGEN & MSAA policies)**:
  `DF16`/`DF24` MUST be gated by `supportDFFormats && !isNvidia`, PE
  `CheckDeviceFormat` depth-as-texture and `AUTOGEN` policies MUST reflect the
  proved gates, and MSAA (`> 1`) MUST require supported sample counts (`{2, 4, 8}`)
  and RT or DS support (`check_format_df_nvidia_policy_exact`,
  `check_format_depth_as_texture_and_autogen_policy`,
  `check_msaa_requires_rt_or_ds_and_supported_count`).

### Factory Validation & Capability Cross-Consistency Algebra (`F-CAPS-1`, `FactoryCapsAlgebraSemantics`)

Traceability: `R-CORE-1.3`–`1.12`, `R-CAPS-1`–`10`, `R-FORMAT-1`–`16`,
`formal/lean/Dxmt9Semantics/FactoryCapsAlgebraSemantics.lean`,
`src/d3d9/wire/generated/d3d9_format_layout_tables.generated.hpp`,
`src/d3d9/wire/d3d9_format_pairs.hpp`,
`src/d3d9/core/core_format.cpp`, `src/d3d9/pe/d3d9_pe_factory.cpp`.

- **F-CAPS-1.1 (Cross-Method Validation Algebraic Consistency)**:
  `FactoryCapsAlgebraSemantics.lean` formalizes uniform `(adapter, deviceType)`
  gating (`validateFactoryAdapterAndDevType`), `CheckDeviceType`,
  `CheckDepthStencilMatch`, and `CheckDeviceFormatConversion` alongside
  `FormatCapsSemantics` (`R-VERIF-35`), proving global cross-method invariants
  (`factory_adapter_and_devtype_gate_uniform`,
  `buggy_factory_missing_devtype_check_refuted`,
  `check_device_type_fullscreen_alpha_compat`, `check_depth_stencil_match_sound`,
  `check_format_conversion_unknown_reflexive_symmetric`,
  `buggy_format_conversion_accepting_unknown_refuted`).
- **F-CAPS-1.2 (Shader-Model Cap & `D3DCAPS9` Internal Consistency)**:
  `resolveShaderModelCaps(rawSetting)` (`0..3+`, `R-CAPS-10`) emits valid D3D9
  `D3DVS_VERSION`/`D3DPS_VERSION` pairs (`0/0`, `vs_1_1/ps_1_4`, `2_0`, `3_0`)
  with consistent `supportsVs20`/`supportsPs20` and bounded `maxVsConst`
  (`shader_model_caps_consistent`, `shader_model_caps_exact_versions`).
- **F-CAPS-1.3 (Single Reflected Factory Validation Table)**:
  The proved validation predicates are reflected into
  `src/d3d9/wire/generated/d3d9_format_layout_tables.generated.hpp` and shared
  across `d3d9_pe_factory.cpp`, `d3d9_format_pairs.hpp`, and `core_format.cpp`,
  eliminating PE-vs-Unix drift in `D3DERR_INVALIDCALL` vs `D3DERR_NOTAVAILABLE`.
  *Exclusions:* Live macOS display enumeration and Metal GPU runtime feature
  probes remain in native/Wine tests.
