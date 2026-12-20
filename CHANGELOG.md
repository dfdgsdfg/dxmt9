# Changelog

All notable changes to **dxmt9** are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.1] - 2026-12-21

### Fixed
- **DirectWire queue rejection cleanup**: `DirectEncodeQueue::enqueueWireChunk`
  now moves rvalue chunks into a local owner before delegating to
  `enqueueWireChunkPreserve`, ensuring rejected chunks immediately release
  handles and slabs while preserving deferred shared-ring retry semantics.
- **FFP vertex-color fallback (`629596e8`)**: Fall back `D3DMCS_COLOR1` /
  `D3DMCS_COLOR2` to `D3DMCS_MATERIAL` when vertex colors are absent (Lean 4
  verified).
- **`D3DPOOL_DEFAULT` VRAM budget & `D3DPOOL_MANAGED` mirrors (`30a7042d`)**:
  Enforce `F-CORE-3.3` DEFAULT-pool VRAM budget checks and preserve repeated
  MANAGED-pool mirrors.
- **Test & formal-binding alignment**: Updated bridge opcode count checks
  (`97 -> 98`), YUV StretchRect format assertions, live `src/` callers for
  `resetPoolDefaultBlocked` and `resolveAppProfilePriority`,
  `formal/MANIFEST.toml` registration for `dxmt9_async_present_ring.hpp` and
  active formal obligations (`F-BACK-6.*`, `F-BACK-7.1`, `F-CFG-1.3..1.4`,
  `F-CORE-5.1..5.3`, `F-QUERY-1.4`), and `clang-format` cleanup across 26 files.

### Added
- **DXVK-aligned D3D9 options, Steam-optional app profiles & opt-in workarounds
  (`0d2bfb26`)**:
  - Added DXVK-aligned D3D9 configuration options (`floatEmulation=Strict` with
    MSL/Direct AIR cache isolation and `MTLMathModeSafe`, `lenientClear`,
    `countLosableResources`, `deviceLossOnFocusLoss`, `allowDiscard`,
    `allowDirectBufferMapping`, `modeCountCompatibility`, `textureMemory`,
    `extraFrontbuffer`).
  - Added zero-regex, Steam-optional multi-signal app detection
    (`dxmt9.appProfile` > optional Steam AppID > exe basename > `-game` cmdline
    > directory markers > parent dir fallback), `[profile:<id>]` INI sections,
    and built-in game profiles.
  - Added opt-in legacy compatibility workarounds (`ignoreLockBounds`,
    `drawTimeUpload`, `aliasSameSizeDepth`, `queryEventImmediate`,
    `queryFlushImmediate`, `maxDisplayResolutions`), all defaulting to OFF.
- **Rendering, video & display features (`1618662a`, `043ae482`)**:
  - FFP flat shading (`D3DRS_SHADEMODE`).
  - YUV StretchRect decoding (`YV12`, `NV12`, `YUY2`, `UYVY`).
  - HDR output, ProMotion clock-rate pacing, and DXMT shared texture interop.
  - Opt-in decoupled latest-frame async presenter and low-latency JIT pacer.
- **Third-party notices (`2a982301`)**: Added `THIRD_PARTY_NOTICES.md` with
  upstream license notices and non-affiliation disclaimers.

### Changed
- **Experiments cleanup (`cea89437`)**: Pruned obsolete `experiments/`
  harnesses, legacy samples, synthetic perf probes, and stale suites; relocated
  `conf-d3d9-triangle` to `tests/integration/d3d9_triangle/` and `tool-winctl`
  to `tools/winctl/`; retired dangling gitignored `experiments/output/`
  evidence references from `tests/conformance/d3d9/MANIFEST.toml`.

## [0.1.0] - 2026-12-20

### Licensing & Wine Ecosystem Alignment
- **Relicensed dxmt9 to GNU LGPL v2.1 or later (`LGPL-2.1-or-later`)** to align
  with the Wine internal ecosystem (`COPYING.LIB`). Third-party vendored
  subprojects (`subprojects/applegpu`, `subprojects/perfetto`) retain their own
  upstream license and notice files.

### Direct3D 9 to Metal 4 Core Architecture
- **Three-binary PE / Unix / Metal 4 split**:
  - `d3d9.dll` (PE32 / PE64 / ARM64EC / ARM64X): user-facing `IDirect3D9Ex` /
    `IDirect3DDevice9Ex` COM surface, PE-native `StateBlock`, schema-stable V2
    DirectWire command recorder, and zero-copy shared command/upload/query rings.
  - `winemetal_dxmt9.dll` / `winemetal_dxmt9.so` (Universal `arm64` + `x86_64`
    Mach-O): code-generated `wine_unix_call` bridge with ABI-hash lockstep
    (`DXMT9_WINEMETAL_CALL_ABI_HASH`) and direct Metal 4 encoding (`MTL4*`).
- **Dual Shader Backend (Direct AIR + MSL)**:
  - D3D9 bytecode (`vs_1_1`–`vs_3_0`, `ps_1_1`–`ps_3_0`) decoder, SSA IR +
    optimizer, Direct LLVM Bitcode v2 / Apple AIR `.metallib` emitter, MSL
    fallback translator, and Fixed-Function Pipeline (FFP) generator.
  - Async `MTL4Compiler` pipeline cache with rolling `.delta.0..3` `MTL4Archive`
    persistence and prewarm support.
- **Metal 4 TBDR & Resource Management**:
  - Chunk Pass DAG analysis, pass merging, TBDR subpass fusion (UMA-constant
    and 1-stage FFP), store elision, fullscreen overwrite `DontCare`, and O(1)
    active-pass RAW hazard tracking.
  - Static/transient split `MTLResidencySet`, heap manager, transient arena,
    dynamic buffer rename rings, sequence-ID watermark reclamation, and
    `CAMetalLayer` / macdrv WSI presentation (`borderless` and 1x logical
    Retina defaults configurable via `dxmt9.conf`).

### D3D9 API & Format Compatibility
- **Formats & Swizzles**:
  - Fixed `D3DFMT_ATI2` (3Dc / DXN) shader-read swizzle to `(G, R, 1, 1)` on
    `BC5_RGUnorm` (matching D3D9 hardware and Wine/Unigine normal-map uploads).
  - Fixed `D3DFMT_A2B10G10R10` (`MTLPixelFormatRGB10A2Unorm`) and
    `D3DFMT_A2R10G10B10` (`MTLPixelFormatBGR10A2Unorm`) bit-order mapping and
    `supportsBgr10A2` capability gating.
  - Full support for `D3DFMT_NULL` colorless RT, `ATOC` / `A2M1` alpha-to-coverage,
    hardware shadow comparison (`D24S8` `sample_compare` PCF), Vertex Texture
    Fetch (`D3DVERTEXTEXTURESAMPLER0..3`), `SetStreamSourceFreq` instancing,
    user clip planes, point sprites, `EVENT` / `OCCLUSION` / `TIMESTAMP` queries,
    and `D3DPERF_GetStatus`.
- **Multithreaded Device Safety (`D3DCREATE_MULTITHREADED`)**:
  - Full PE entry serialization (`PeRecorderGuard` / `D3D9PeChildOperationGuard`)
    across all device and child COM entry points (`Create*`, `Draw*`, `Present`,
    `Lock*`/`Unlock*`, `GetSurfaceLevel`/`GetCubeMapSurface`/`GetVolumeLevel`,
    `CreateQuery`, `CreateAdditionalSwapChain`, swapchain methods, and state
    accessors) plus `CoreDevice::resourceRegistryMutex_` and atomic
    `nextHandle_`.

### Formal Verification & Test Coverage
- **Lean 4 (`formal/lean/`)**: 378+ core-only machine-checked theorems covering
  ring wraparound, wire V2 bounds, format/swizzle/10-bit packed bit layout,
  coordinates/rasterization, shader/FFP semantics, state blocks, and zero-drift
  C++23 constexpr reflection tables.
- **TLA+ / TLC (`formal/tla/`)**: 105 safety models, 12 weak-fairness progress
  models, and 320 negative-control counterexamples — including
  `PeMultithreadedSerialization` (`F-REC-1.3`) and static Meson guard auditing
  (`dxmt9-pe-multithreaded-guard-audit`).
- **Validated Real-World Benchmarks & Workloads**:
  - 3DMark2001 SE (via dxwrapper D3D8→D3D9), 3DMark03, 3DMark05, 3DMark06,
    Street Fighter IV Benchmark, Unigine Sanctuary 2.3, Unigine Tropics 1.3,
    Unigine Valley 1.0, Resident Evil 5 Benchmark, Devil May Cry 4 Benchmark,
    and Final Fantasy XI Official Benchmark 3.
