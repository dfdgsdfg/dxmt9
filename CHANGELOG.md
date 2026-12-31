# Changelog

All notable changes to **dxmt9** are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.3.1] - 2026-12-31

### Added
- **NotProton per-game Steam plugin packaging & `--notproton` install mode
  (`4ce862e41`)**: Added `packaging/notproton/{dxmt9.conf,dxmt9-bridge.conf,
  install-notproton.sh,README.txt}`, `scripts/tools/package_notproton.py`,
  `./install.sh --notproton`, `notproton/*.conf` inclusion in
  `package_app_local.py`, and `.github/workflows/release.yml` publication of
  `dxmt9-v0.3.1-notproton.{tar.gz,zip}`. Ships a zero-collision
  `variants/dxmt9-bridge.conf` runner variant (`winemetal_dxmt9.so` +
  Wine-builtin-stamped `winemetal_dxmt9.dll`) alongside unstamped native
  `d3d9.dll` (plus `libc++.dll`/`libunwind.dll`), optional 32-bit `d3d8.dll`,
  and per-game `DXMT9_*` choice knobs across CrossOver Rosetta and ARM64/FEX
  runners.
- **Untrusted TBDR pass scheduler with certified safety boundary (`232c2922b`,
  `cf8b63e67`)**: Generalized `planShadowPassHoist` into a dependency-safe TBDR
  pass scheduler separated from a certified safety boundary, runtime schedule
  certification, `REORDER_END` trace framing, nondeterministic/refinement Lean 4
  proofs, and `TbdrPassScheduleRefinement` TLA+ model checking.
- **Triggered Perfetto capture, control plane, `xctrace` sidecar & MCP server
  (`6dc8ed408`, `4e79375cd`)**: Added triggered capture rules, an `AF_UNIX`
  control plane, an `xctrace` sidecar, and a trace-analysis MCP server.
- **Lean 4 `dxmt9_cpp_header%` AST compiler & shared `FormalFsm`/`SeqId`
  (`f900eb224`, `896d248aa`, `7586b7b4a`, `cf8b63e67`)**: Added declarative
  Lean→C++23 AST/symbol-table header compilation, migrated 3 policy headers,
  extracted `RenameRing` types and bounded planner loops, and introduced the
  shared `FormalFsm<Model, EffectOps>` shell, `SeqId<Tag>`,
  `PeDirectRingSlabLease` FSM, and typed TBDR clear decisions.
- **Experiment harness ergonomics (`bf1760b0f`, `ab6de3f55`, `423da8807`)**:
  Added macOS Desktop 1 auto-switching and Wine window foregrounding, automatic
  SFIV result saving via the `X` key into `result.json`, and bounded/retried
  3DMark06 autorun window dumps.

### Changed
- **DirectRing 32-slab pressure-tiered budget (`ab39e078b`, `ae77f2a5c`,
  `61858f30a`, `e90032b9d`, `4cc4ed9b2`)**: Widened DirectRing slab tiers up to
  32 slabs behind Lean-bound constants, added pressure-tiered VA budgeting with
  tier-overshoot protection, filtered one-shot dynamic probes, dropped the
  phantom `+1` retirement stamp, and encapsulated the slab lease boundary.
- **MANAGED partial GPU patch overlay (`eaf78ae4e`, `843e2ee7a`, `38e92579d`)**:
  Chained `MANAGED` partial GPU patches via a bounded FIFO overlay ordered by
  `SharedCommandRing` sequence ID, with zero-copy sealing for single-span
  patches.
- **TBDR subpass fusion, query & residency optimizations (`add740157`,
  `aefa60900`, `c3fd96e2e`, `cf0c5b089`, `0a6bd15d6`, `88a2d56e4`)**: Unlocked
  in-order UMA UP and pure buffer-upload subpass fusion, proved
  `float4(v0.xyz, 1)` VS transforms and per-slot fusion pre-filtering, pooled
  `readbackSurface` staging buffers, elided static residency churn,
  pre-published query chunks, elided zero-work `EVENT` CBs, suppressed
  CPU-bound prefix cuts, and unified deferred-CB timeout policy.
- **Documentation & rules consolidation (`f2aaac6da`, `1b40055ed`, `877654fa0`,
  `903dbaaab`)**: Consolidated formal/verification specs and rules onto the live
  `formal/` topology, `R-VERIF-22.5`–`22.12`, six-stage red-first/fuzz workflow
  (`R-VERIF-1.9`), and cohesion/boundary-isolated testing rules.

### Fixed
- **Adversarial P0/P1/P2 correctness & concurrency fixes (`3f96cf153`,
  `81485fde3`, `5540b3934`, `8302ed8c8`, `c0c0b070a`, `bf1fe67ca`,
  `f7de328ce`)**: Fixed memory safety, patch ordering, zero-work and Dekker
  races, shutdown and single-flight stop races, occlusion dead-draw skipping,
  atomic waterline updates, H7 fast path, MCP SQL validator bypass, inline
  `DXMT9_CONFIG` parsing, trigger semantics, multi-fire tracking, fallback
  query sequence clearing, spin backoff, and Pool boundary encapsulation.
- **TBDR fusion, `CppExtract.lean` TCB & FSM hardening (`13490f917`,
  `8218319c6`)**: Closed subpass-fusion inverted-tail, `NullRt` handle erasure,
  `RS_CULL_MODE` dead-draw divergence, and `hasInPassClear` safety gaps; hardened
  `CppExtract.lean` literal/signed/default/fold codegen,
  `PeDirectRingSlabLease` FSM invariants, and Pilot 1/2 differential oracles;
  hardened archive compaction and ignored root-level `default.profraw`
  (`7c2342c45`).

## [0.3.0] - 2026-12-30

### Added
- **Native 32-bit Direct3D 8.1 shim (`d3d8.dll` → `d3d9.dll`) (`2e1835b66`,
  `ff0f11402`, `955a27bce`, `4c89349e4`, `610e9118d`, `fd40fd517`)**: Shipped a
  native 32-bit `d3d8.dll` shim delegating to `d3d9.dll` (reading the same
  `dxmt9.conf` / `DXMT9_*` knobs), backed by Lean 4 `Dxmt9D3d8` proofs (61
  core-only theorems), TLA+ models, Ephyra fuzzing, a 20-case x86 PE
  conformance suite, and 4 real-world D3D8.1 benchmark harnesses (`UT2003
  Demo`, `Codecreatures Pro`, `X2: The Threat Rolling Demo`, `FFXI Bench 3`).
- **CrossOver `CX_ROOT` overlay, ARM64X builtin & standalone prefix install
  (`7a529adc6`, `8b3bcd2a2`, `7a3aa774d`, `a68147f0c`)**: Added non-destructive
  `./install.sh --crossover` bottle overlay support (leaving `CrossOver.app`
  unmodified), ARM64X hybrid Wine-builtin packaging, standalone
  `./install.sh --wine-prefix` install/uninstall mode, and automatic
  `FEX_X87REDUCEDPRECISION=1` setup for FEX WoW64 prefixes.
- **Zero-config `winehq-owned-layer` fallback (`88f7a38ca`)**: Added an
  automatic AppKit/Objective-C `WineWindow` layer path for stripped upstream
  WineHQ, Heroic, Gcenx, and CrossOver 26.x `winemac.so` builds.
- **Fast Sync (`Async+DSync`) deadline scheduler & enriched Metal HUD
  (`495f1e6d5`, `5377779a7`, `f521841c4`)**: Added
  `CAMetalDrawable.presentedTime` deadline scheduling across `60` / `120` /
  `144+` Hz displays, expanded Metal HUD Custom Metrics (`Actual FPS`, present
  mode, options, `Draws / Passes / CB`, `GPU / Present Wait`), and added
  below-refresh hitch bottleneck diagnostics.
- **Certified `_pp` selective FP16 ALU lowering (`4d349007a`, `ee7f3427b`,
  `aede5ade7`, `7e2f5e856`, `67afe5d8b`, `a7d82ee59`, `3e5df34a0`)**: Added
  default-ON `D3DSPDM_PARTIALPRECISION` (`_pp`) FP16 ALU narrowing
  (`DXMT9_PP_FP16=1`, opt-out via `0`) with `MTL4Archive` persistence,
  lane-aware backward/forward precision hazard closure, exact-f16 literal
  constant cloning, and `CastF32ToF16` output elision under a unidirectional
  Lean SSOT boundary.
- **Flight recorder, LRU cache pruning & APFS CoW templates (`2fce7fd85`,
  `2cdcfb06c`, `940b45aca`)**: Added a lock-free always-on flight recorder with
  automatic `.flight` dump on crash/hang, total-size LRU pruning for shader
  archives, and default APFS Copy-on-Write cloning from per-runtime `_base`
  templates.
- **TLAPS & GenMC concurrency verification (`f4be0d2d8`, `f39609783`,
  `f740472a5`)**: Added Wave 1 & Wave 2 TLAPS inductive safety proofs and 5
  Wave 2 GenMC concurrency harnesses.

### Changed
- **Default async presentation & GPU in-flight pacing (`1524228a1`,
  `f928d7b22`)**: Enabled `DXMT9_ASYNC_PRESENT=1` (`Async+DSync`) by default
  for uncapped `ImmediateUnlocked` presents, coalescing scene and present work
  into a single Metal 4 command buffer with bounded GPU in-flight pacing.
- **FEX / ARM64 WoW64 PE optimizations (`1ab92901f`, `5c4463e87`, `873bff325`,
  `1229dcf1f`, `97ee3f270`, `a38497157`, `e2c7d302d`)**: Isolated lock-free hot
  draw/state paths into `.textnv` stamped with PE `VolatileMetadata`
  (`.voltbl`), enabled SSE4.1/4.2 codegen (removing hot x87 `long double` and
  `cmpxchg8b`), added ST/MT dual-vtable dispatch (`F-REC-1.6`), ST epoch-pinned
  bindings (`F-REC-1.8`), Lean-proved `DynamicMirror` + `DirectRing` rotation,
  and flat `D3D8WrapperCache`.
- **Metal 4 TBDR & Direct AIR codegen optimizations (`7cb7a0ef6`, `f979f7edc`,
  `3e7c1379c`, `5ec942f20`, `e6f259e6f`, `4ee75bdb9`, `edaf53937`)**: Added
  certified TBDR overwrite kill, lookahead store elision with deferred pass
  close lookahead behind the L2 formal policy boundary, fused multi-clear
  coalescing, unified 4-mode `DirectPsoMemo` with dirty-tracked FFP key cache,
  and Tier-1 self-dot / Tier-2 `fmin`+`rsq` lowering.
- **Unidirectional architecture stratification (`acf16ab73`, `736692d6b`,
  `b72e48156`, `708494cc6`)**: Stratified `src/d3d9/pe/` (7 layers),
  `src/dxmt9/shader/` (6 layers), `src/dxmt9/metal/` (6 layers),
  `src/dxmt9/present/`, and remaining Unix subsystems into DAGs enforced by
  static boundary audits, backed by 1,337 core-only Lean 4 theorems and 566
  TLC model-check configs.
- **Benchmark docs & refreshed results (`3cc5a5282`, `decf2bead`, `9a4a2f093`,
  `6a1af0645`, `4cf3226c7`)**: Split benchmark tables into
  `docs/performance_arm64.md` (all 25 ARM64 `dxmt9` cells refreshed for
  `3e5df34a0`) and `docs/performance_x86_64.md` (all 17 CrossOver 26.3
  `CX_ROOT` cells refreshed alongside Gcenx Wine 11.16 and DXVK/KosmicKrisp
  baselines), keeping ARM64 highlights in `README.md`.

### Fixed
- **Direct AIR PSO fallback & async deadline-miss detection (`f90b601ef`,
  `d5a39b4fd`)**: Retried failed Direct AIR PSO builds via the MSL backend and
  ignored steady composited pipeline offsets in async deadline-miss detection
  (Lean-proved).
- **Unsequenced moves & CI verification (`053aac9df`, `8d28ee625`, `2556b9dc7`,
  `9135a905e`)**: Hoisted
  hash reads before `std::move` in `dxmt9_shader_request.cpp`, gated
  early-return `encodePreparedPresentMetal4` presentation status callbacks on
  `prepareAttempted`, unwrapped two `kCounterTable` rows for diagnostic
  capture, covered i686-only `src/d3d8/*` sources in `run_clang_tidy_diff.py`
  via `--pe-x86-build`, and formatted drifted C/C++/ObjC++ sources.
- **Archive, WSI, observability & template fixes (`01cc15075`, `352e8ae74`,
  `17072d1fb`, `7f1e6185f`, `f740472a5`, `583f66f9a`, `a84fc4d35`)**: Enforced
  compacted base archive byte-retention floors, sized borderless fullscreen
  windows to monitor bounds, switched Win32 file probes to
  `GetFileAttributesW`, fixed flight-recorder seqlock fences, fixed encoder
  warm allocation, and stripped wineboot-copied runtime overlay DLLs from
  `_base` templates.

## [0.2.2] - 2026-12-26

### Added
- **Tier 1 legacy D3D7/D3D8/D3D9 compatibility pack (`e42c7ed6`)**: Added
  `D3DTADDRESS_MIRRORONCE` address caps (`0x20`), `D3DRS_CLIPPING=FALSE` →
  `MTLDepthClipModeClamp`, legacy formats (`X4R4G4B4` default-enabled via
  `d3d9.supportX4R4G4B4`, `A4L4`, and `L6V5U5`/`X8L8V8U8`/`CxV8U8` lossless
  `RGBA16Float` upload/readback), `D3DRS_TWEENFACTOR` FFP vertex tweening
  (MSL + Direct AIR), and `D3DRS_DITHERENABLE` 16-bit RT 4×4 Bayer dithering
  (MSL + Direct AIR), backed by Lean 4 proofs and dual-backend Metal GPU
  oracles.
- **Tier 2 legacy compatibility pack via Metal 4 Mesh Shaders (`9f1b029e`)**:
  - Unified `MTL4MeshRenderPipelineDescriptor` emulation for `D3DFILL_POINT`
    (exact homogeneous clip-space projective culling) and `D3DRS_WRAP0..15`
    (shortest-arc cylindrical coordinate unwrapping across triangles and lines,
    including SM3 `TEXCOORD8..15`), keeping the regular Direct AIR / `StageIn` /
    `DirectPsoMemo` hot path zero-overhead when inactive.
  - Completed `strictFloatEmulation` guards for `kD3DSIO_POW` (`pow(x, 0) = 1`)
    and `kD3DSIO_CRS` (`0 * Inf/NaN = 0`) synced with `Dxmt9D3dbcValidator`.
  - Added `P8`/`A8P8` GPU compute palette LUT expansion
    (`Pool::expandPalettizedTextureLevelOnGpu`, MRC `ScopedObjC` ownership) and
    32-bit word packing in `expandP8SubresourceToBackend`.
  - Added Lean 4 `MeshPrimitiveSemantics`, `StateFormatSemantics::resolvePalettizedTexelRgba`,
    and `TbdrPassKernelSemantics` dirty-bit theorems (606 core-only semantics
    theorems, zero drift) plus Metal GPU oracle coverage.
- **ARM64 Wine & FEX troubleshooting guide (`b2179344`)**: Added native ARM64
  Wine / FEX troubleshooting guidance (`docs/troubleshooting.md` §10) covering
  PE/unix architecture pairing, `FEX_X87REDUCEDPRECISION`, `FEX_DISKCACHE`,
  `FEX_DYNAMICL1CACHE`, `FEX_SMCCHECKS` livelock caveats, TSO/sync modes,
  `RetinaMode=N`, and `WINEDEBUG=+seh` / `d3d9=b` fault isolation.

### Changed
- **Lean 4 `CppExtract` direct extraction & state unification (`a3894836`,
  `5f5c02db`, `b08f5045`, `c57882e4`)**: Direct-extracted proved
  ring/query/pass/binding-shadow/PSO-memo kernels, unified `SubresourceLockFsm`
  and tagged `BufferBackingMode`, introduced strongly-typed `ProgressLedger`
  with Lean-extracted fail-stop rebase, and extracted `ChunkValidateV2` slice
  bounds and loop-free O(1) `BumpRing` segment-capacity doubling.
- **FFP MSL → SSA IR unification (`d8d9a3f0`)**: Unified `makeFfpVertexSource`
  and `makeFfpPixelSource` onto the shared SSA IR lowering pipeline
  (`dxmt9_ffp_shaders.cpp` 1,877 → 583 lines).
- **Documentation & hygiene (`d18a2e4f`, `4e726992`, `10b94484`, `3b43200b`)**:
  Documented Lean 4 translation validation and TLA+ models in `README.md`,
  formatted drifted C/C++/ObjC++ sources, ignored offline Ephyra `Cargo.lock`,
  and untracked/ignored local-only `docs/performance/` notes (with plain-text
  spec references and a clean-checkout guard in `audit_perf_docs_sources.py`).

### Fixed
- **ABI validator & corpus AIR certification (`8e92207c`, `e42c7ed6`)**: Fixed
  semantic output provenance in `Dxmt9MslValidator` (17 MSL ABI rejects),
  post-ABI routing for SM1.x `ps_1_1..1_3` AIR (14 AIR rejects),
  leaf-rewritten `LoadInput` provenance on `psPointSprite`, R46 mismatched
  depth-attachment TBDR tracing, and `clang-tidy` designated initializers.
- **Subresource lock, benchmark & CI fixes (`5f5c02db`, `12f9db5d`, `a1ab40db`)**:
  Fixed Cube `READONLY` `UnlockRect` erroneously marking autogen dirty, cleared
  stale lock state on UMA commit failure, passed `isExtended` in
  `dxmt9_bench_gpu`, and fixed CI/WSI script tests.

## [0.2.1] - 2026-12-25

### Fixed
- **Buffer upload rejection fallback (`7641f9c4`)**: Added
  `DirectEncodeQueue::enqueueBufferUploadPreserve` and switched
  `device_c_resources_buffer.cpp` to preserve `task.copies` and `replayToken`
  across queue rejection so synchronous fallback `memcpy` no longer reads from
  a moved-from vector or drops replay-token lifetime.
- **Completion & resource-pool use-after-move fixes (`7641f9c4`)**:
  - Moved `DirectEncodeQueue::recordPendingCompletion` cold-path immediate
    retire into a dedicated local `DirectWireCompletionRecord`.
  - Captured `hasMetalTexture` before moving `record` in YUV `createSurface`,
    and computed `usedParentTexture` before moving `view` in
    `createSubresourceSurface`.
- **Test/tool unsequenced moves (`7641f9c4`)**: Eliminated unsequenced
  `code.hash` / `std::move` argument evaluations in shader test and runner
  helpers (`agx_case_emitter.cpp`, `shader_runner_dxmt9.cpp`,
  `semantics_lean_diff_shader_ffp.cpp`,
  `shader_d3dbc_certified_validation_spec.cpp`), and annotated the intentional
  moved-from `ReplayTokenGuard` check. Added a queue rejection regression test
  in `direct_wire_queue_spec.cpp`.
- **Headless CI & release workflow (`7641f9c4`)**:
  - Return skip code `77` in `direct_wire_routing_spec.cpp` when Metal 4 is
    unavailable, moved it to the `gpu` suite (and `targeted_gpu_specs` in
    `run_tsan_ubsan.sh`), and guarded the live LUID probe in
    `core_d3d9_shared_handle_spec.cpp`.
  - Passed `--no-suite gpu` in `.github/workflows/ci.yml` for headless
    `macos-26` runners.
  - Updated `.github/workflows/release.yml` to remove the 404 Sikarugir Wine
    download, link both unix providers via `-Dwine_unix_link_stubs=true` with
    ThinLTO, audit/ad-hoc sign `.so` providers, package all three release
    bundles (`arm64-wine`, `x86_64-wine`, `app-local`) with license/notices, and
    skip publishing when the tag release already exists.

## [0.2.0] - 2026-12-25

### Added
- **End-to-end Lean 4 certified translation validators & SSOT reflection**:
  Added certified validators and C++23 constexpr reflection tables covering
  D3DBC decode, SSA IR lowering/optimization, Direct AIR bitcode emission,
  MSL/runtime ABI, TBDR pass lowering, Shader↔TBDR cross-validation
  (`Dxmt9CrossValidator` / `DXMT9_CERTIFY_CROSS`), and D3D9 API constant SSOT
  (`839b8e04`, `ee01a387`, `48615e34`, `36aa7ed8`, `18e85c0e`, `ea0d0a33`,
  `f11e425b`, `703a68bb`, `7f89271d`, `0d347a94`, `86548fa6`).
- **Certified shader & TBDR optimizations**: Added fragmentless/lazy draw
  elision, exact interval/splat/FMA/AIR reductions, and single-source TBDR pass
  emission with DFW witnesses (`dac76a1d`, `49a90322`, `ee43a213`).
- **Frame interpolation & pacing foundations (`e36eb3ac`)**: Specified Metal 4
  frame interpolation and added the `PrevAnchor` ring and half-refresh JIT
  pacer.
- **Static concurrency contracts & sanitizer lane (`d2b0bd3e`)**: Enforced
  Clang thread-safety, nonblocking, and use-after-move contracts across native
  builds and added the TSan + UBSan verification suite.
- **Fuzzing, prefix tooling & benchmarks**: Added 6-zone Ephyra fuzzing and
  multi-thread ring stress suites (`bedb57c1`, `b0be79cc`), `wine-prefix` setup
  and `RetinaMode=N` / staging audits (`541c30b3`), `FEX_X87REDUCEDPRECISION=1`
  default for ARM64 harnesses (`2fc487af`), Gothic 3 / HoMM5 / FlatOut 2 /
  SupCom FA launchers, and 2026-12-24/25 benchmark baselines across CrossOver
  Preview (ARM64), Hadron 0.4.1 (ARM64), and Sikarugir 11.0 r2 (x86_64)
  (`fb619538`, `3178c76e`).

### Changed
- **Architecture consolidation Waves 0–3 (`c62a9a1f`, `cf2a48b9`, `5833beb4`)**:
  Unified control-plane transactions, established a single device-health
  authority and archive compaction coordinator, merged regular and fused TBDR
  pass policy into one engine, and consolidated draw-variant/PSO projection.

### Fixed
- **Five rounds of adversarial review & Round 5 Release Blocker Pack
  (`a82d9385`)**:
  - **D3D9 API & PE/Unix bridge**: Format- and mip-chain-aware VRAM accounting
    in `CreateTexture` (`d85d0867`), Gothic 3 initial full `MANAGED` `READONLY`
    texture locks (`c6de2292`), CPU-pool `D3DLOCK_READONLY` preservation
    (`1face9f0`), `D3DLOCK_DISCARD` sanitization (`ef2af462`), 32-bit WoW64 ring
    end-address bounds and 8-byte payload-first chunk alignment (`e3edf922`,
    `2f91f122`), `COPY`/`FLIP` swapchain creation, `AUTOGENMIPMAP` and
    `GenerateMipSubLevels`, `ProcessVertices` sync, windowed `0x0` backbuffers,
    oversized resource handling, Win32 color cursors (`b1acebfa`), and
    `StateBlock` shader constants.
  - **Concurrency & resource lifetime**: Fixed encode-worker self-deadlock on
    dirty `MANAGED` buffers, `PACE_PRESENT` wakeup on ingest failure, orphan
    blit accounting, present-ordinal recovery, archive compaction delta-unlink
    abort, upload-vs-write ordering, and back-to-back `UpdateTexture` copy loss.
  - **Shaders & TBDR**: Preserved cross-RT clears in subpass fusion and
    clear-only MSAA resolves; fixed `ps_1_x` projection, PSO-key projection
    state, and `COUNT4` varyings; fixed `vs_1_1` `log`/`logp` semantics and
    `breakc` constants; fixed FFP clip-plane distance and `FVF` fallback,
    `StretchRect` channel swizzles, VTF float-RT channel fill, read-only depth
    barriers, and deferred/depth-alias/upload-blit RAW hazards (`cc08a781`).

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
