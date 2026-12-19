---
type: "Spec Gap"
title: "D3D9 Gap"
description: "Implementation and evidence gaps for the D3D9 frontend."
tags: [specs, gap, d3d9]
---

# D3D9 Gap

Active implementation and evidence gaps for D3D9. Rollup: [root gap index](../gap.md). Per-API inventory: [D3D9 API coverage inventory](gap_d3d9.md). Wine-oracle test mapping (`268/268`): [Wine D3D9 test inventory](../tests/gap_d3d9_wine_test.md).

## Active D3D9 Layer Gaps

| Area | Status | Missing work / evidence | Requirements |
|---|---|---|---|
| Unpatched WineHQ WSI target | not started | `winehq-owned-layer:<runtime-id>` protocol admitted, but frontend cold integration and x64/WoW64 runtime qualification do not exist yet (adapter owned by [winemetal gap](../winemetal/gap.md)). | `R-CORE-WSI-1.1`, `4.1`, `R-WMB-19` |
| Windowed WSI upstream consumer & headless target | partial | Owned headless target (`SurfaceProtocol::Headless` / `HeadlessPresentOutput`) is implemented for NULL/desktop windows; remaining work: replace retired `ExtEscape` compatibility path with planned upstream cross-process surface Unix-call consumer, expand WoW64/macdrv ABI breadth, and rerun Wine `test_desktop_window` conformance. | `R-CORE-WSI-1.1`, `1.2`, `4.1`, `R-WMB-20` |
| WSI deferred surface & Alt/Cmd+Tab | partial | `d3d9.deferSurfaceCreation` and `d3d9.handleAltTab` are implemented in PE/core; Wine WSI and fullscreen focus-switch runtime verification remain open. | `R-CORE-WSI-1.3`, `5.1` |
| `DXMT9_LAYER_FRAMEBUFFER_ONLY` × backbuffer readback | partial | Backbuffer allocation is independent of `CAMetalLayer` drawable, but no Wine PE conformance test verifies swap-chain `Lock`/`GetRenderTargetData` with `DXMT9_LAYER_FRAMEBUFFER_ONLY=1`. | `R-CORE-WSI-6.1`, `6.2` |
| [Wine display modes](spec.md#12-wine-display-modes) | partial | [Builtin x64 and WoW64](../../tests/conformance/d3d9/evidence/wine-display-modes-20261215.md) match the primary Wine display and exercise fullscreen creation and reset. App-local factory creation is blocked by [Wine loader support](../deploy/gap.md). Live display changes and rotated or interlaced outputs still need runtime coverage. | `R-CORE-1.8.2`–`1.8.5`, `1.16`, `10.2`–`10.4` |
| Factory validation | partial | Broaden Wine coverage of adapter bounds, adapter formats, resource types, `CheckDeviceType` and `CheckDeviceMultiSampleType`. | `R-CORE-1.*` |
| PE `d3d9.dll` export profile | partial | Core + `Direct3DCreate9On12` / `D3DPERF_*` / `DebugSetMute` work; optional `PSGP*` / `DebugSetLevel` compatibility profile needs explicit audit if adopted. | `R-CORE-1.*` |
| Device `Reset`/`ResetEx` & fullscreen `CreateDevice` | partial | Lost-device gating and swap-effect/backbuffer validation exist; exact `CreateDevice` HRESULT propagation and full Wine `test_reset_resources` / `test_lost_device` matrix remain open. | `R-CORE-2.*`, `R-CORE-4.*` |
| `IDirect3D9Ex` & `IDirect3DDevice9Ex` parity | partial | Ex QI gating and `ResetEx`/`PresentEx` work; display-mode/`CreateDeviceEx` validation, exact HRESULT propagation, real `D3DPOOL_DEFAULT` cross-process IOSurface/Win32 handles, real present stats, `SetConvolutionMonoKernel`/`ComposeRects` (`E_NOTIMPL`), and Wine `d3d9ex.c` breadth remain open. | `R-CORE-4.*`, `gap_d3d9.md` §D.5 |
| StateBlock matrix breadth | partial | `VERTEXSTATE`/`PIXELSTATE`/full capture and uniform invalidation work; full Wine `test_state_block_savedstates` byte-level equality sweep remains open. | `R-CORE-3.*` |
| CommandChunk / DirectWire barrier & hazard audit | partial | Numeric-v2 chunk records, DirectWire ingress/encode, and core hazard specs pass; broader barrier/hazard alignment remains under audit. | `R-CORE-11.14`–`11.18` |
| PE recorder fault injection & runtime breadth | partial | Production transition algebra and commit/StateBlock settlement pass; bridge/capture fault injection, remaining identity/model binding, and Wine wild breadth remain open in [recorder gap](recorder/gap.md). | `R-CORE-REC-*` |
| Shader IR & decoder parity | partial | Direct AIR (`DXMT9_SHADER_AIR_BACKEND=1`) and unified `IrModule` are live; remaining items: backend shader-hash attribution and vkd3d decoder-oracle coverage diff. | `R-CORE-SHADER-7.3`, `8.*` |
| D3DBC real-world batch gate dumps | partial | `dxmt9-shader-air-batch-gate` + SFIV `450/450` pass; capture local 3DMark05/06 shader dumps under `experiments/shader-dumps/` and close any surfaced opcodes/fallbacks. | `R-CORE-SHADER-12.*` |
| Format table, vendor FOURCC & SR-blocked visual gates | partial | `RESZ`/`NULL` central classification audit in `formatTable()`; `TEXBEM`/`TEXDEPTH`/`test_mipmap_upload` and SR-blocked raster fixtures (`bumpenvmap`, pretransformed varying, `VFACE`, FP special tolerance) remain deferred. | `R-FORMAT-*`, `gap_d3d9.md` |
| PE query submission hints | implemented (bounded) | [Default adaptive EVENT and grouped OCCLUSION](queries/spec.md#31-pe-submission-hints-r-core-115g) have x86/x64 coverage. [CoP Day](../../docs/performance/baselines/baselines-cop-query-submission-20261215.md) has one observation per follow-up setting and slower late frames with grouping. Cross-title performance, shared-slot failures and concurrent Reset remain unqualified. | `R-CORE-11.5(g)` |
| Query subsystem & replay drain qualification | partial | Async fences, Metal occlusion, `MTL4CounterHeap` `TIMESTAMP*` providers, and replay drain are default-enabled. [M1 and Wine controls](../../docs/performance/baselines/baselines-pass-planning-20261216.md#visibility-across-encoders) cover multipass results and native inherited fusion. Deferred END promotion, matched replay-drain timing and driver-fault disjoint recovery remain open. | `R-CORE-8.2`, `11.5` |
| PE implicit backbuffer / container lifetime breadth | partial | Private allocation credits and atomic transitions pass local/PE runs; exhaustive concurrent parent-effect refinement and full failed-`Reset`/COM-family matrix remain open. | `R-CORE-4.9.1` |
| Runtime compatibility overrides under Wine wild | partial | Adapter/aspect-ratio/shader-model/vram/DPI overrides pass native `dxmt9-runtime-config-spec`; Wine wild verification remains open. | `R-CORE-1.16`–`1.18`, `2.9`, `R-CAPS-10` |
| CPU software vertex processing (`ProcessVertices` / SWVP) & P8 runtime | partial | Core FFP + programmable VS `ProcessVertices`, SWVP draw fallback, and P8/A8P8 native expansion work; exotic texture/lighting/clipping edge cases, P8 direct core storage, and Wine conformance rerun after unixlib-path repair remain open. | `gap_d3d9.md` §A–D |
| Formal F1: Device Lifecycle & Scene FSM | planned | Prove Base/Ex `Active`/`Lost`/`NotReset`/`Reset` transition operator, `POOL_DEFAULT` count=0 gate, and `BeginScene`/`EndScene` toggle in Lean 4 + `Reset` in-flight drain in TLA+. | `F-CORE-2.1`–`2.3` |
| Formal F2: Query Public API FSM & `GetDataSize` | planned | Prove `Signaled`/`Building`/`Issued` query API FSM, per-type `BEGIN`/`END` table, `GetData` return classification, and reflected `GetDataSize` table in Lean 4. | `F-QUERY-1.1`–`1.3` |
| Formal F3: Factory Validation & Caps Algebra | planned | Prove cross-method consistency across `CheckDeviceType`, `CheckDepthStencilMatch`, `CheckDeviceFormatConversion`, MSAA, and `d3d9.shaderModel` caps with shared reflected tables. | `F-CAPS-1.1`–`1.3` |
| Formal F4: D3DBC Validator & Tex-Sample/Derivative Parity | planned | Prove D3DBC structural/stack-balance validator soundness and `TEXLDP`/`TEXLDL`/`TEXLDD`/`TEXBEM`/`DSX`/`DSY` MSL↔Direct AIR parity in Lean 4. | `F-SHADER-2.1`–`2.3` |
| Formal F9: COM Ownership & VRAM Conservation | planned | Prove dual external/internal COM RefCount, implicit container credit conservation (Lean 4 + TLA+), and non-wrapping `GetAvailableTextureMem` saturation. | `F-CORE-3.1`–`3.3` |
| Formal F11a/F12b: SWVP↔GPU Refinement & `HRESULT` Atomicity | planned | Prove CPU `ProcessVertices` ↔ GPU FFP/VS algebraic refinement and lossless fail-closed PE↔Unix `HRESULT` propagation in Lean 4. | `F-CORE-4.1`–`4.2` |
