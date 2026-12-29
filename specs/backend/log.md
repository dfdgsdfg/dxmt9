---
type: "Spec Log"
title: "Backend Log"
description: "Accepted architectural decisions for the Metal 4 backend and memory/pass pipeline."
tags: [specs, log, backend]
---

# Backend Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-12-09] decision | Unify backend on Metal 4 DirectWireEncode over three-ring shared transport

- Context: Maintaining dual legacy command-chunk replay, Metal 3 encoder paths, discrete-GPU staging policies, and PE↔Unix shader service RPCs duplicated lifetimes and locks across hot paths.
- Decision: Make Metal 4 DirectWireEncode over `SharedCommandRing`, `SharedUploadRing`, and `SharedQueryTable` (`R-BACK-45.x`) the sole backend execution path, backed by Direct AIR + MSL dual shader backends and Apple Silicon UMA assumptions; delete legacy replay, Metal 3 tracing, and shader RPC shims.
- Consequences: Collapses CPU encoding to single-pass ingress with zero discrete-VRAM shadow copies; removes fallback execution paths and concentrates lifetime safety on sequence-ID waterlines.
- References: [direct-wire-encode/spec](direct-wire-encode/spec.md), [metal4/spec](metal4/spec.md)

## [2026-12-12] decision | Formalize Conservative vs TBDR pass lowering with store-keeping subpass fusion and upload-free islands

- Context: Apple Silicon TBDR architectures pay heavy DRAM bandwidth when unnecessary render-pass loads/stores split passes, yet verifying TBDR pass optimizations requires an un-fused differential reference.
- Decision: Standardize deterministic `Conservative` vs `TBDR` lowering (`DXMT9_PASS_LOWERING`, `R-BACK-46.x`) over Metal 4, scanning contiguous upload-free pass islands for shadow-pass hoisting, proven fullscreen overwrite `MTLLoadActionDontCare`, and store-eliding/store-keeping multi-subpass fusion gated by PS 2D affine `1:1` coordinate proofs and WAR alias guards.
- Consequences: Preserves bit-exact differential GPU oracle testing against `Conservative` mode while eliminating intermediate DRAM traffic inside self-contained islands; subpass fusion falls back to MSL until Direct AIR tile inputs are prioritized.
- References: [pass-lowering/spec](pass-lowering/spec.md)

## [2026-12-12] decision | Adopt zero-copy UMA managed buffers, split residency locks, and allocation-free encode caches

- Context: Whole-queue `mutex_` serialization, `std::function`/`shared_ptr` completion closures, `unordered_map` lookups, and CPU buffer rotations dominated Metal 4 encode CPU time.
- Decision: Split `HeapManager` and `MTLResidencySet` (`staticSet_` / `transientSet_`) locks from `CommandQueue`, replace per-CB closures and fail latches with lock-free POD pools, move hot encode tables to flat open-addressed caches, suballocate `<= 4 KiB` direct rings onto packed `16 KiB` pages, and map `D3DPOOL_MANAGED` buffers directly onto page-aligned UMA storage with GPU partial-lock patching for large buffers.
- Consequences: Removes heap allocations and global lock contention from the encode thread at the cost of explicit lock ordering, `AtomicAspectMask`/waterline tracking, and TLA+ refinement maintenance.
- References: [metal4/spec](metal4/spec.md), [memory-lifetime/spec](memory-lifetime/spec.md)

## [2026-12-13] decision | Direct-bind float shader constants via 1-hop zero-copy UMA constant ring

- Context: Re-uploading 256-register float shader constant banks through the command chunk and `constRing_` copied hundreds of megabytes per run on constant-heavy workloads.
- Decision: Write dirty direct VS/PS constant banks and indexed-float flat slices (`kUmaFlatBank`) directly from PE into a GPU-visible low-4GB UMA ring (`D9CSharedConstRingHeader`) using SM2/SM3 static register-bound analysis (`analyzeD3dbcConstMeta`), and bind ring offsets directly on Metal 4 command buffers via `setVertexBufferAddress`/`setFragmentBufferAddress` with `UmaLive <-> ShadowSync` promotion on static banks.
- Consequences: Cuts per-draw constant bandwidth to one CPU write with monotonic GPU completion cursor reclamation; requires explicit materialization before inline partial constant updates.
- References: [memory-lifetime/spec](memory-lifetime/spec.md)

## [2026-12-13] decision | Replace shared_ptr replay residency with lock-free monotonic ReplayWaterlineTracker

- Context: Per-snapshot `std::shared_ptr<void>` replay residency tokens made draw/upload snapshot structs non-trivial and forced atomic refcount traffic and WoW64 heap-spill paths when ring slots saturated.
- Decision: Stamp lock-free monotonic `lastReplaySeq` waterlines (`ReplayWaterlineTracker` / `ReplayTokenGuard`) onto buffer rename entries and `HandleArena` teardown reclaim, making draw/upload snapshot records trivially destructible, and block on busy `SharedCommandRing` slots instead of spilling to heap buffers.
- Consequences: Eliminates refcount churn and silent ~20 MiB WoW64 heap-spill blowups; requires destruction order (`directEncodeQueue_` / `directWireSlabPool_` declared after `pool_`) so encode workers drain before storage reclaim.
- References: [memory-lifetime/spec](memory-lifetime/spec.md), [d3d9_pe_device_recorder.cpp](../../src/d3d9/pe/device/d3d9_pe_device_recorder.cpp)

## [2026-12-13] decision | Split D3D9DeviceImpl hot/cold state and inline child binding for 32-bit Rosetta paths

- Context: A ~108 KiB `D3D9DeviceImpl` footprint, function-local `__cxa_guard_acquire` env checks, and virtual COM overhead degraded i686 Rosetta 2 instruction-cache locality and stack frames on draw/state setters.
- Decision: Partition `D3D9DeviceImpl` hot/cold state by moving ~76 KiB of cold tables (`StateBlockRecorded`, transforms, sparse scratch) to lazy heap storage, hoist env checks into process-wide cached globals (`d3d9_pe_hot_knobs.hpp`), compress dirty scans into single-word category/constant summaries, and bind hot COM resources via vtable-guarded inline `PeHotChildHeader` headers with lock-free atomic refcounts.
- Consequences: Shrinks PE device footprint by >80% and removes virtual calls/guard locks from hot setters; hot COM struct changes must keep [pe_device_abi_manifest.toml](../../scripts/check/pe_device_abi_manifest.toml) synchronized.
- References: [d3d9/recorder/spec](../d3d9/recorder/spec.md)

## [2026-12-20] decision | Adopt opt-in HedgehogWSI-style decoupled latest-frame presenter and closed-loop JIT pacer

- Context: Under uncapped `ImmediateUnlocked` presentation, `[CAMetalLayer nextDrawable]` can stall the producer thread on Core Animation's 3-drawable pool; under VSync FIFO, post-input blocking wait adds avoidable input latency.
- Decision: Add strictly opt-in `dxmt9.asyncPresent` (5-slot private Metal texture ring, mutex/CV — explicitly not wait-free, single presenter thread acquiring `nextDrawable` before `claimFreshestReady()`, independent blit `MTLCommandQueue`, `std::shared_ptr<AsyncLatestFrameRingState>` callback ownership) and `dxmt9.lowLatencyPacer = off | vsync_jit | ema` (closed-loop residual-wait servo), keeping both OFF by default so macOS Direct-to-Display (`framebufferOnly`), HDR/EDR, ProMotion VRR, and Wine `CAMetalLayer` behavior remain unchanged unless opted in. Raw mouse input coalescing (`winemac.drv`) is explicitly excluded from `d3d9.dll` scope.
- Consequences: Verified formally via Lean 4 (`TexturePolicyPresentSemantics.lean`) and TLA+ (`AsyncLatestFrameRing.tla` + 3 named negative controls) before implementation.
- References: [requirements.md](requirements.md) (`R-BACK-6.17`–`6.18`, `F-BACK-6.1`–`6.3`), [spec.md](spec.md)

## [2026-12-21] decision | Add opt-in same-size depth backing aliasing for INTZ/depth-surface titles

- Context: Titles such as GTA IV render scene depth to a standalone depth-stencil surface and z-test or sample a separate same-size `INTZ` texture assuming driver-level memory aliasing.
- Decision: Add opt-in `d3d9.aliasSameSizeDepth` (`R-BACK-5.17`, `F-BACK-7.1`) using a `weak_ptr`-keyed `(width, height, bucket)` registry of non-memoryless `StorageModePrivate` `RenderTarget | ShaderRead` textures (`Depth16Unorm` vs `Depth32Float_Stencil8`/`Depth24Unorm_Stencil8`), unifying `resolveOwningTextureId` via `aliasGroupId` and clearing `undefinedAspectMask`.
- Consequences: Preserves strict independent depth textures by default (`False`) while enabling safe TBDR/hazard-tracked depth aliasing when opted in or selected by the `gta-iv` profile.
- References: [requirements.md](requirements.md) (`R-BACK-5.17`, `F-BACK-7.1`)

## [2026-12-22] decision | Extend HedgehogWSI async ring with PrevAnchor pinning and half-refresh JIT pacing for Metal 4 frame interpolation

- Context: Opt-in 2x frame interpolation via GPU Optical Flow + `MTL4FXFrameInterpolator` requires simultaneous immutable access to $(F_{n-1}, F_n)$ and steady half-refresh producer pacing to avoid micro-judder while offsetting causal interpolation delay against VSync queue wait.
- Decision: Keep both extensions opt-in and default OFF inside `src/dxmt9/present/dxmt9_async_present_ring.hpp`: add a single pinned `PrevAnchor` slot state (`R-BACK-6.19`, `F-BACK-6.5`) retired on stop/resize/disable, and add half-refresh JIT pacing (`2 * displayPeriodNs`) plus `resolveDualTickCadenceNs` (`R-BACK-6.20`, `F-BACK-6.4`), leaving the runtime Optical Flow + `MTL4FXFrameInterpolator` pass (`R-BACK-6.21`) tracked in `frame-interpolation/gap.md`.
- Consequences: Preserves exact `R-BACK-6.17`–`6.18` behavior when disabled; closes TLA+/TLC and Lean 4 formal contracts for the ring and pacer foundations ahead of GPU shader/presenter wiring.
- References: [frame-interpolation/spec](frame-interpolation/spec.md), [frame-interpolation/requirements](frame-interpolation/requirements.md) (`R-BACK-6.19`–`6.21`, `F-BACK-6.4`–`6.5`)

## [2026-12-29] decision | Enable decoupled latest-frame async present by default for ImmediateUnlocked and enforce GPU in-flight present limit on prefix-split frames

- Context: Unified `mach_absolute_time` Perfetto traces and Option 2 A/B runs on Apple M1 (macOS 27 `Composited`) proved that periodic red HUD spikes and large throughput drops in synchronous mode came from `[CAMetalLayer nextDrawable]` stalling on WindowServer's 60.0 Hz VSync (`9.3 ± 0.4 ms mod 16.667 ms`, 15.8–31.5 ms per stall), unaffected by `DXMT9_LAYER_FRAMEBUFFER_ONLY=0`. Additionally, `dxmt9_direct_encode_worker.mm` skipped `waitWorkerGpuInFlightPresentLimit` whenever a preceding prefix chunk left `lastDeferredSeq != 0 || ops.hasActiveCommandBuffer()`, allowing 3+ presents in flight and exhausting the 5-slot async ring on X2 (`present_skipped = 7,037`).
- Decision: Default `dxmt9.asyncPresent` (`DXMT9_ASYNC_PRESENT`) to `True` while keeping the Lean-proved `asyncPresentEligible` gate unchanged (uncapped `ImmediateUnlocked`, no frame limit/clock/headless/capture/mirror; opt-out via `0`/`False`) and gating `MTLTextureUsageShaderWrite` on `metalFxSpatial` to preserve lossless DCC/FBC by default. Remove the `lastDeferredSeq == 0 && !ops.hasActiveCommandBuffer()` bypass before `waitWorkerGpuInFlightPresentLimit(chunk.presentOrdinal, kMaxGpuInFlightPresents)` so `PresentFrameLatency.tla` (`GpuInFlightPresentBound <= 2`) holds even on prefix-split frames and `AsyncLatestFrameRingState` slot occupancy stays bounded (`<= 3/5` without anchor pinning). Keep PE `shouldPublishCommandPrefix` gated on `submittedPresentOrdinal <= completedPresentOrdinal` (`inFlight == 0`): a 6-title A/B test relaxing it to `<= 1` inflated `D3DLOCK_DISCARD` copy traffic (`05-gt3`: `111 -> 366 MB`) and regressed `05-gt3` (`193.60 -> 175.46`), `cop-rain` (`158.33 -> 150.96`), `05-gt1` (`95.77 -> 91.97`), and `Heaven 4.0` (`78.12 -> 76.48`, `prefixes 22.6%`).
- Consequences: Eliminates synchronous `nextDrawable` VSync stalls (`0` slow acquire waits) on uncapped `ImmediateUnlocked` presents, preserves chunk-level TBDR lookahead and low `D3DLOCK_DISCARD` copy traffic, and eliminates async ring exhaustion skips on prefix-split frames (`X2`: `present_skipped 7,037 -> 0`, `present_ordinal_boundary_waits 20,498 -> 0`).
- References: [requirements.md](requirements.md) (`R-BACK-6.17`), `PresentFrameLatency.tla`, `AsyncLatestFrameRing.tla`, `CommandStreamRefinement.tla`

## [2026-12-29] decision | Default async-present CAMetalLayer displaySyncEnabled on and upgrade Metal HUD Custom Metrics with Actual FPS

- Context: With `dxmt9.asyncPresent = True` and `CAMetalLayer.displaySyncEnabled = NO`, Unigine Heaven 4.0 High (`1280×720`) showed short-period Frame Interval zig-zag jitter and 2-queue GPU contention (`81.09 FPS`, `gpu p50 11.165 ms`). Testing `displaySyncEnabled = YES` strictly on the decoupled async presenter's `CAMetalLayer` flattened Metal HUD Frame Interval to a steady `60.00 FPS / 16.67 ms` line while improving rendered throughput to `83.07 FPS` (`+2.44%`, `gpu p50 10.328 ms`, `present_skipped = 0`, `gpu_errors = 0`). Separately, macOS 26/27 `libMTLHud` rendered legacy `_CADeveloperHUDProperties` `addLabel:after:` / `updateLabel:value:` entries as an empty `Custom Metrics` block.
- Decision: Add Lean-proved `resolvePresentLayerDisplaySync` and `hudActualFpsCenti` (`TexturePolicyPresentSemantics.lean`), default `dxmt9.asyncPresentDisplaySync` (`DXMT9_ASYNC_PRESENT_DISPLAY_SYNC`) to `True` while keeping `ImmediateUnlocked` producer pacing unlocked (opt-out via `0`/`False`), add refresh-rate-agnostic `CAMetalDrawable.presentedTime` feedback-based late-latch deadline scheduling (`AsyncPresentDeadlineController` + Lean-proved `computeAsyncPresentTargetVsyncNs`, `computeAsyncPresentSleepNs`, `stepAsyncPresentLeadNs`, `refineAsyncPresentPeriodNs`, single `displayPeriodNs` supporting 60/120 ProMotion/144+ Hz with interruptible pre-`nextDrawable` wait), and upgrade `dxmt9_hud.mm` to prefer macOS 26+ `FPMTLMetricsServiceInternal` selectors (`addMetric:name:unit:nameColor:valueColor:visualType:options:`, `updateLabelMetric:label:`, `removeMetric:`) with legacy fallback, publishing live `Actual FPS` in both `minimal` and `full` HUD modes independent of `DXMT9_PERF_COUNTERS`.
- Consequences: Smooth display-locked cadence (queue depth 1, minimal latency) across 60/120/144+ Hz displays on Metal HUD alongside full uncapped rendered FPS visible directly in `Custom Metrics` (`Actual FPS`), with zero extra runtime overhead when `MTL_HUD_ENABLED` is off.
- References: [requirements.md](requirements.md) (`R-BACK-6.16`, `R-BACK-6.17`), `TexturePolicyPresentSemantics.lean`
