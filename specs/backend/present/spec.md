---
type: "Spec"
title: "Presentation Modes & Pacing Spec"
description: "Taxonomy, selection rules, orthogonal timing schedulers, 4-layer architecture, runtime ordering, and formal verification mapping for VSync, Sync, Async Unsynced, and Fast Sync presentation modes."
tags: [specs, backend, present, wsi, spec]
---

# Presentation Modes & Pacing Spec

## Overview

This specification defines the taxonomy, selection rules, orthogonal timing
controllers, 4-layer module architecture, runtime ordering, and formal
verification mapping for `dxmt9`'s four presentation modes: **`VSync`**,
**`Sync`**, **`Async Unsynced`**, and **`Fast Sync` (`Async+DSync`)**.

Related documents:

- [Backend requirements](../requirements.md) (`R-BACK-6.1`–`6.18`, `F-BACK-3.3`, `F-BACK-6.1`–`6.3`)
- [Backend log](../log.md) (2026-12-20 and 2026-12-29 ADRs)
- [Backend gaps](../gap.md)
- [Frame interpolation spec](../frame-interpolation/spec.md) (`R-BACK-6.19`–`6.21`)
- [D3D9 WSI spec](../../d3d9/wsi/spec.md) (`HWND` / `CAMetalLayer` binding and lifecycle)
- [Configuration guide](../../../docs/configuration.md) (user-facing knobs and comparison table)
- [ARM64 performance provenance](../../../docs/performance_arm64.md)

---

## 1. The Four Presentation Modes

`dxmt9` separates **presentation delivery policy** (the four modes below) from
**timing, phase scheduling, and frame limiting** (§3).

| Mode | Trigger | `CAMetalLayer.displaySyncEnabled` | Producer / Render Pacing | Metal 4 CB Split | Queue Depth & Latency | Power / Thermals | Metal HUD `Present` |
|---|---|---|---|---|---|---|---|
| **`VSync` (`FIFO`)** | Effective interval `>= 1` (`D3DPRESENT_INTERVAL_ONE`–`FOUR`, `d3d9.presentInterval = 1..4`, with `DXMT9_DISABLE_VSYNC=0`) | `NO` with `presentAfterMinimumDuration:` (or `YES` when caller passes `layerDisplaySync = true`) | Locked to `refreshHz / interval` | Mandatory split (`PresentCbSplit`) | Up to 2–3 drawables (~16.7–50 ms) | Lowest (only drawn at display rate) | `VSync Paced` (or `VSync`, `Clock <Hz>Hz`, `Cap <N>`) |
| **`Sync` (`Immediate`)** | `ImmediateUnlocked` (`SyncInterval == 0`, `d3d9.presentInterval = 0`, or `DXMT9_DISABLE_VSYNC=1`) with `dxmt9.asyncPresent = False` or any async-ineligibility gate (§2) | `NO` | Unlocked (unless capped by `maxFrameRate` / `presentClockHz`) | Mandatory split (`PresentCbSplit`) | Effective latency `1` (`R-BACK-6.10`); subject to 15–31 ms `Composited` pool stalls | VSync OFF (or capped) | `Sync` (or `Sync+EMA`, `Sync+PreAcq`, `Cap <N>`, `Clock <Hz>Hz`) |
| **`Async Unsynced`** | Eligible uncapped `ImmediateUnlocked` + `dxmt9.asyncPresentDisplaySync = False` (`DXMT9_ASYNC_PRESENT_DISPLAY_SYNC=0`) | `NO` | Unlocked (5-slot ring) | Coalesced single CB when layer props match | Minimal software wait; continuous blits contend with scene queue and cause scanout beat jitter | VSync OFF | `Async Unsynced` |
| **`Fast Sync` (`Async+DSync`)** *(default for uncapped Immediate)* | Eligible uncapped `ImmediateUnlocked` + `dxmt9.asyncPresent = True` + `dxmt9.asyncPresentDisplaySync = True` | `YES` strictly on the decoupled async presenter layer | Unlocked (5-slot ring, `Actual FPS` uncapped) | Coalesced single CB when layer props match | Queue depth `1` via `presentedTime` deadline (~5–8 ms vs ~33–50 ms FIFO); `sleepNs == 0` below refresh | VSync OFF (intermediate frames still rendered) | `Async+DSync <Hz>Hz` |

### 1.1 `VSync` (`FIFO` — Synchronous Paced / Display-Synced)

- `preparePresentMetal4()` and `canCoalescePresentMetal4()` in
  `src/dxmt9/present/wsi/dxmt9_presenter.mm` call `resolvePresentPacing()` with
  `layerDisplaySync = false`. Standard `VSync` (`effectiveInterval >= 1`, no
  `presentClockHz` override) therefore resolves to
  `PresentPacingModeKind::PacedDuration` with
  `minimumPresentDuration = effectiveInterval / safeHz` and submits via
  `[mtlDrawable presentAfterMinimumDuration:]` (or `[mtlDrawable presentAtTime:]`
  when `dxmt9.presentClockHz >= 24.0`). `PresentPacingModeKind::DisplaySynced`
  (`CAMetalLayer.displaySyncEnabled = YES`) is taken whenever a caller passes
  `layerDisplaySync = true` into `resolvePresentPacing()`.
- Drawable acquisition executes synchronously on the Encode thread
  (`AcquirePolicy::Sync` default, or opt-in `AcquirePolicy::PreAcquire`).
- Present MUST execute in its own Metal 4 command buffer (`PresentCbSplit`) so
  `[q waitForDrawable:]` / `[q signalDrawable:]` never wraps multi-pass scene
  or upload work.
- Appends `+JIT`, `+EMA`, or `+Pre` suffixes in the Metal HUD `Present` row
  when those opt-in features are active.

### 1.2 `Sync` (`Immediate` Synchronous — Direct Drawable Acquire)

- Selected when `ImmediateUnlocked` is requested and either the user opts out
  (`dxmt9.asyncPresent = False` / `DXMT9_ASYNC_PRESENT=0`) or any async
  eligibility guard fails (§2).
- `CAMetalLayer.displaySyncEnabled` MUST be `NO` (`R-BACK-6.2`).
- Drawables are acquired directly via `[mtlLayer nextDrawable]` on the Encode
  thread (or `AcquirePolicy::PreAcquire`) inside a split Present CB
  (`[q waitForDrawable:]` → encode → `[q signalDrawable:]` →
  `[mtlDrawable present]`).
- When `maxFrameLatency` remains at the engine default (`4`), the scheduler
  MUST narrow effective frame latency to `1` (`R-BACK-6.10`).
- On macOS WindowServer `Composited` mode, direct `nextDrawable` calls stall on
  the 3-drawable pool (15.8–31.5 ms per stall measured on Apple M1). This mode
  remains essential for GPU captures, frame-cap/clock pacing, mirror
  readbacks, and opt-out baseline debugging.

### 1.3 `Async Unsynced` (Decoupled 5-Slot Latest-Frame Ring, Unsynced Layer)

- Selected when an uncapped `ImmediateUnlocked` present passes all eligibility
  checks and `dxmt9.asyncPresentDisplaySync = False`
  (`DXMT9_ASYNC_PRESENT_DISPLAY_SYNC=0`).
- The producer and Metal 4 queue render into a bounded 5-slot
  `MTLStorageModePrivate` texture ring (`AsyncLatestFrameRingState`, owned by
  `AsyncPresenter`) and coalesce scene + present into one Metal 4 command buffer
  when `canCoalescePresentMetal4()` succeeds.
- A single `QOS_CLASS_USER_INTERACTIVE` presenter thread waits for `ReadyLatest`,
  calls `[mtlLayer nextDrawable]` with `displaySyncEnabled = NO` (no deadline
  sleep), late-latches `claimFreshestReady()`, and blits to the drawable on an
  independent Metal 3 `MTLCommandQueue`. Superseded ready slots return straight
  to `Free`.
- Eliminates Encode-thread `nextDrawable` stalls, but unsynced continuous blits
  contend with the Metal 4 scene queue for GPU time and induce short-period
  scanout beat jitter (measured on Unigine Heaven 4.0 High, 1280×720:
  `81.09` FPS with zig-zag Frame Interval vs `85.86` FPS in `Fast Sync`; see
  [ARM64 performance](../../../docs/performance_arm64.md)).

### 1.4 `Fast Sync` (`Async+DSync` — Mailbox + `presentedTime` Deadline Scheduling)

- Default mode for eligible uncapped `ImmediateUnlocked` presents
  (`dxmt9.asyncPresent = True` and `dxmt9.asyncPresentDisplaySync = True`).
- Conceptually equivalent to Vulkan `VK_PRESENT_MODE_MAILBOX_KHR` / NVIDIA Fast
  Sync / AMD Enhanced Sync combined with Just-In-Time (`presentedTime`)
  deadline late-latching.
- The producer and Metal 4 queue remain completely unlocked (identical 5-slot
  ring and single-CB coalescing as `Async Unsynced`, so rendered `Actual FPS`
  is uncapped). Only the decoupled async presenter's layer sets
  `CAMetalLayer.displaySyncEnabled = YES` via Lean-proved
  `resolvePresentLayerDisplaySync()`.
- `AsyncPresentDeadlineController` drives a refresh-rate-agnostic
  `displayPeriodNs` deadline (`60 / 120 ProMotion / 144 / 240+ Hz` initialized
  from `DisplayCaps.refreshHz` and refined from `CAMetalDrawable.presentedTime`
  with outlier rejection). Before calling `[mtlLayer nextDrawable]`, the
  presenter thread executes an interruptible `waitUntilDeadlineOrStop()` until
  `V_next - leadNs`, then immediately late-latches `claimFreshestReady()`.
- Keeps Core Animation queue depth at `1`, incurs `sleepNs == 0` when rendering
  below display refresh, limits presentation blits to at most one per refresh
  cycle (removing dual-queue GPU contention), and delivers a tear-free flat
  display cadence (`Async+DSync 60Hz`, `Async+DSync 120Hz`, etc.). GPU power
  and thermals remain equivalent to VSync OFF because intermediate discarded
  frames are still rendered.

---

## 2. Mode Resolution & Eligibility Rules

`canCoalescePresentMetal4()` and `Presenter::prepareCommandsMetal4()` in
`src/dxmt9/present/wsi/dxmt9_presenter.mm` MUST derive their mode and layer
properties from the same single source of truth:

1. `resolvePresentPacing()` (`src/dxmt9/present/policy/dxmt9_present_policy.hpp`)
   delegates interval resolution to Lean-extracted
   `pipeline::generated::resolvePresentPacingMode()`
   (`src/dxmt9/metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp`)
   and computes `displaySyncEnabled`, `minimumPresentDurationSec`,
   `cpuFramePeriodNs`, `useClockPacing`, and `clockHz`.
2. `resolvePresentFramePlan()` (`src/dxmt9/present/policy/dxmt9_present_policy.hpp`)
   delegates to Lean-extracted `asyncPresentEligible()`,
   `resolvePresentHdrActive()`, `resolvePresentLayerDisplaySync()`, and
   `resolvePresentLayerPixelFormat()` to return a single `PresentFramePlan`.

```mermaid
flowchart TD
  Start["Present request (appInterval, config, DisplayCaps)"] --> Pacing["resolvePresentPacing()"]
  Pacing --> IsImm{"isImmediatePresent?"}
  IsImm -- "No (interval >= 1, cap, or clock)" --> VSyncPath["VSync / PacedDuration / Clock / CpuCap (Sync CB split)"]
  IsImm -- "Yes (ImmediateUnlocked)" --> Elig{"asyncPresentEligible()"}
  Elig -- "No (any demotion gate)" --> SyncPath["Sync (displaySyncEnabled = NO, CB split)"]
  Elig -- "Yes" --> DSync{"asyncPresentDisplaySync?"}
  DSync -- "No" --> AsyncPath["Async Unsynced (5-slot ring, displaySyncEnabled = NO)"]
  DSync -- "Yes" --> FastSyncPath["Fast Sync / Async+DSync (5-slot ring, displaySyncEnabled = YES, presentedTime deadline)"]
```

### Demotion Gates (`asyncPresentEligible() == false` → `Sync`)

Any one of the following six conditions MUST demote an `ImmediateUnlocked`
present from `Async Unsynced` / `Fast Sync` to synchronous `Sync`:

1. `dxmt9.asyncPresent = False` (`DXMT9_ASYNC_PRESENT=0`)
2. `d3d9.maxFrameRate > 0` (active frame-rate cap)
3. `dxmt9.presentClockHz >= 24.0` (active ProMotion clock pacing)
4. Headless / offscreen output (`output_ != nullptr`)
5. Active Metal GPU capture (`DXMT9_METAL_CAPTURE_DESTINATION`)
6. Pending present-mirror reservation (`hasPendingMirror == true`, e.g. `GetFrontBufferData`)

---

## 3. Orthogonal Timing, Scheduling & Frame-Limiting Layers

Delivery mode (how frames move from producer to `CAMetalLayer`) and timing
control (when the presenter or producer wakes) are independent layers:

| Controller / Knob | Scope | Role | Default |
|---|---|---|---|
| `AsyncPresentDeadlineController` (`src/dxmt9/present/policy/dxmt9_present_pacer.hpp`) | `Fast Sync` (`Async+DSync`) only | Independent Just-In-Time latency reducer; without it, Mailbox still runs tear-free at display refresh but Core Animation fills 2–3 queued drawables (33–50 ms stale frames). Tracks `presentedTime` phase/period and blit completion EMA (`leadNs` clamped within Lean-proved bounds) to keep queue depth at `1`. | Active whenever `Fast Sync` is active |
| `LowLatencyFramePacer` (`dxmt9.lowLatencyPacer = off \| vsync_jit \| ema`, `R-BACK-6.18`) | Synchronous paths (`VSync` / `Sync`) | `vsync_jit`: closed-loop servo shifting residual FIFO blocking wait before `nextDrawable` (never active on `ImmediateUnlocked`). `ema`: paces CPU ahead of GPU execution (`EMA(gpuExecNs - cpuBuildNs)`). | `off` |
| `PresentClockScheduler` & limiter (`d3d9.maxFrameRate`, `dxmt9.frameLimiterMode = auto \| metal \| cpu \| clock`, `dxmt9.presentClockHz`, `R-BACK-6.13`) | Synchronous override (disables async ring) | Enforces target FPS via `presentAfterMinimumDuration:` (clean divisor / `metal`), `presentAtTime:` (ProMotion `clock` / non-divisor `auto`), or monotonic `nextFrameDeadlineNs()` CPU sleep (`cpu` / fallback `auto`). | `0` (disabled), `auto` |
| Frame interpolation foundation (`R-BACK-6.19`–`6.21`) | Opt-in extension over `AsyncLatestFrameRingState` + `LowLatencyFramePacer` | Adds `PrevAnchor` slot pinning, half-refresh JIT lock (`2 * displayPeriodNs`), and `resolveDualTickCadenceNs()`. See [frame-interpolation/spec](../frame-interpolation/spec.md). | Disabled / planned runtime pass |

---

## 4. Building Blocks & 4-Layer Architecture (`src/dxmt9/present/`)

The presentation subsystem enforces a strict 4-layer unidirectional DAG
(`policy -> {async | hud} -> wsi`, with `async` and `hud` mutually isolated),
audited by `scripts/check/audit_dxmt9_layer_boundaries.py`:

| Layer | Files | Key Symbols & Responsibilities |
|---|---|---|
| `policy/` (Rank 0, pure C++23, zero Metal/ObjC) | `src/dxmt9/present/policy/dxmt9_present_policy.hpp`, `src/dxmt9/present/policy/dxmt9_present_pacer.hpp`, `src/dxmt9/present/policy/dxmt9_async_present_ring.hpp` | `resolvePresentPacing`, `resolvePresentFramePlan`, `PresentFramePlan`, `nextFrameDeadlineNs`, `PresentClockScheduler`, `LowLatencyFramePacer`, `AsyncPresentDeadlineController`, `resolveDualTickCadenceNs`, `AsyncLatestFrameRingState`. |
| `async/` (Rank 1, decoupled engine) | `src/dxmt9/present/async/dxmt9_async_presenter.hpp`, `src/dxmt9/present/async/dxmt9_async_presenter.mm` | `AsyncPresenter` sole owner of `ring_`, `deadline_`, `displaySyncEnabled_`, `displayRefreshHz_`, 5 private slot textures, residency owner, dedicated Metal 3 `presentQueue_`, and `QOS_CLASS_USER_INTERACTIVE` thread (`barrierAndReset`, `acquireSlot`, `runLoop`, `shutdown`). |
| `hud/` (Rank 1, observation, WSI-independent) | `src/dxmt9/present/hud/dxmt9_hud.hpp`, `src/dxmt9/present/hud/dxmt9_hud.mm` | `HudOverlay`, `HudPresentKind`, `HudPresentSnapshot`, `HudRuntimeOptions`, `formatHudPresentModeValue`, `formatHudOptionsValue`, `formatHudActualFps`. Dynamic `_CADeveloperHUDProperties` integration (`FPMTLMetricsServiceInternal` with legacy fallback). |
| `wsi/` (Rank 2, facade & macdrv binding) | `src/dxmt9/present/wsi/dxmt9_presenter_macdrv.hpp`, `src/dxmt9/present/wsi/dxmt9_presenter_macdrv.mm`, `src/dxmt9/present/wsi/dxmt9_presenter.hpp`, `src/dxmt9/present/wsi/dxmt9_presenter.mm` | `LayerAcquisition`, `releaseLayerAcquisition`, `Presenter` facade orchestrating `AsyncPresenter` + `HudOverlay`, `canCoalescePresentMetal4`, `preparePresentMetal4`, `encodePreparedPresentMetal4`, SDR/HDR/MetalFX Metal 4 encoding, and synchronous `PreAcquire`. |

---

## 5. Runtime Behavior

### 5.1 Synchronous (`VSync` / `Sync`) vs `Fast Sync` (`Async+DSync`)

```mermaid
sequenceDiagram
  participant Enc as "Encode Thread (Metal 4)"
  participant Ring as "AsyncLatestFrameRingState (5 slots)"
  participant Pres as "AsyncPresenter Thread (USER_INTERACTIVE)"
  participant CA as "CAMetalLayer / Display"

  Note over Enc,CA: Synchronous path (VSync or Sync)
  Enc->>Enc: Split scene CB (PresentCbSplit)
  Enc->>CA: nextDrawable() (waitForDrawable / signalDrawable)
  Enc->>CA: presentAfterMinimumDuration / presentAtTime / present

  Note over Enc,CA: Fast Sync path (Async+DSync + presentedTime deadline)
  Enc->>Ring: acquireSlot() -> coalesce scene + present into 1 Metal 4 CB
  Ring-->>Pres: MTL4CommitFeedback (ok) -> ReadyLatest (supersedes older Ready)
  Pres->>Pres: waitUntilDeadlineOrStop() until V_next - leadNs
  Pres->>CA: nextDrawable() (displaySyncEnabled = YES)
  Pres->>Ring: claimFreshestReady() (post-nextDrawable late-latch)
  Pres->>CA: Metal 3 blit queue -> presentDrawable
  CA-->>Pres: addPresentedHandler(presentedTime) -> refine period & leadNs
  CA-->>Ring: addCompletedHandler -> finishPresenting() -> Free
```

### 5.2 Backpressure, Resize Barriers, and Teardown

- **In-flight present bound:** `CommandQueue::waitWorkerGpuInFlightPresentLimit()`
  (`src/dxmt9/metal/runtime/dxmt9_direct_encode_worker.mm`,
  `kMaxGpuInFlightPresents = 2u`) executes even on prefix-split frames so GPU
  occupancy stays bounded (`PresentFrameLatency.tla`) and the 5-slot async ring
  does not exhaust (`<= 3/5` active without anchor pinning).
- **All-busy slots:** If `AsyncPresenter::acquireSlot()` finds no `Free` slot
  (or a resize barrier times out), the encoder MUST skip that present cleanly
  (`prepared.result.skipped = true`) rather than stalling the producer on
  `CAMetalLayer.nextDrawable()`.
- **Generation-tagged barriers:** Layer reconfiguration, resize, or mode
  demotion to `Sync` calls `AsyncPresenter::barrierAndReset()`, which bumps
  `generation`, retires stale `ReadyLatest` slots, waits for in-flight
  `Presenting` slots to finish, and resets `AsyncPresentDeadlineController`
  atomically.
- **Teardown:** `AsyncPresenter::shutdown()` calls `ring_->requestStop()`, joins
  the presenter thread, waits idle for in-flight blits, drains `presentQueue_`,
  resets `deadline_`, and removes slot textures from `residencyOwner_`.
  Completion handlers retain `std::shared_ptr<AsyncLatestFrameRingState>` so
  late callbacks remain memory-safe across concurrent teardown.

### 5.3 Below-Refresh Hitch Diagnostics

When `Fast Sync` (`Async+DSync`) is active, `AsyncPresenter::runLoop()`
classifies only below-refresh / hitch frames via pure
`classifyAsyncPresentHitch()` (`src/dxmt9/present/policy/dxmt9_present_pacer.hpp`)
with zero hot-path overhead on on-time refreshes:

- **Triggers:** `presentedDeltaNs > 1.5 * effectivePeriodNs`,
  `waitReadyNs >= effectivePeriodNs`, `missedDeadline`, or
  `[CAMetalLayer nextDrawable]` returning `nil` (throttled to at most once per
  `max(effectivePeriodNs, 100 ms)` so occluded/minimized windows never flood
  the ring).
- **Precedence:** `DrawableNil` > `PsoCompile` (`psoBuildDelta > 0`) >
  `GpuBound` (`gpuExecNs >= effectivePeriodNs`, propagated from
  `MTL4CommitFeedback` through `AsyncLatestFrameRingState`) > `CpuStarved`
  (`waitReadyNs >= effectivePeriodNs`, or skipped refresh with `sleepNs == 0`)
  > `CompositorMiss`.
- **Sinks:** Records `flight::EventKind::PresentHitch` (packed
  `presentedDeltaUs | waitReadyUs`, `gpuUs | blitUs`,
  `draws | passes | psoBuilds`, `code = cause`), emits an Instant
  `tracing::EventId::PresentHitch` when `tracing::enabled()`, and updates
  `async_present_hitch*` counters in `[dxmt9-perf]`.

---

## 6. Trade-offs / Pros & Cons

#### Approach: `Fast Sync` (`Async+DSync` + `presentedTime` deadline) as default for uncapped `ImmediateUnlocked`

- **Pros:** Unlocks producer/render FPS (`Actual FPS`) and eliminates
  `Composited` 3-drawable stalls on WindowServer; removes dual-queue blit
  contention; achieves tear-free flat cadence across 60/120/144+ Hz displays;
  keeps queue depth at `1` (~5–8 ms latency) with zero added sleep below
  refresh.
- **Cons:** Discarded intermediate frames still consume GPU power and generate
  heat comparable to VSync OFF; requires a bounded 5-slot private texture ring
  and a dedicated `MTLCommandQueue`.
- **Considered alternatives:** `Sync` (rejected as default due to 15–31 ms
  WindowServer `nextDrawable` stalls and forced CB splits); `Async Unsynced`
  (rejected as default due to blit-queue GPU contention and scanout beat
  jitter); `VSync` (rejected as default for apps requesting
  `D3DPRESENT_INTERVAL_IMMEDIATE`, retained whenever apps or users want low
  power/thermals).
- **Why this won:** Delivers the highest throughput, flattest frame intervals,
  and lowest latency simultaneously for uncapped `ImmediateUnlocked` workloads
  while leaving `VSync` and `d3d9.maxFrameRate` intact for power-constrained
  or physics-locked games.

---

## Verification

| Contract | Formal Models & Generated Anchors | Native Tests / Audits | Exclusions |
|---|---|---|---|
| `R-BACK-6.1`–`6.12`, `F-BACK-3.3` | `formal/lean/Dxmt9Semantics/TexturePolicyPresentSemantics.lean` (`resolvePresentPacingModeOrd`, `presentOrdinalBoundaryTarget`, `shouldSplitPresentCommandBuffer`, `workerGpuInFlightPresentTarget`); `formal/tla/present/{PresentFrameLatency.tla, PresentIdAba.tla, PresentCbSplit.tla, WsiPresenterReplacement.tla}` | `dxmt9-present-disable-vsync-spec`, `dxmt9-present-qol-spec`, `dxmt9-semantics-lean-differential-spec` | AppKit / Quartz / WindowServer compositor callback ordering outside formal scope. |
| `R-BACK-6.13`–`6.16` | `TexturePolicyPresentSemantics.lean` (`advanceClockTickNs`, `resolvePresentHdrActive`, `resolvePresentLayerPixelFormat`, `hudActualFpsCenti`, `shouldRefreshHudNs`, `hudSaturatingDelta`) | `dxmt9-present-qol-spec`, live `MTL_HUD_ENABLED=1` visual captures | Private `_CADeveloperHUDProperties` SPI stability on future macOS releases; MetalFX driver internals. |
| `R-BACK-6.17`–`6.18`, `F-BACK-6.1`–`6.3` | `TexturePolicyPresentSemantics.lean` (`asyncPresentEligible`, `resolvePresentLayerDisplaySync`, `computeAsyncPresentTargetVsyncNs`, `computeAsyncPresentSleepNs`, `stepAsyncPresentLeadNs`, `refineAsyncPresentPeriodNs`, `stepJitPacerDelayNs`); `formal/tla/present/AsyncLatestFrameRing.tla` (+ 3 negative controls); `src/dxmt9/metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp` | `dxmt9-present-qol-spec`, `dxmt9-flight-recorder-spec`, `dxmt9-semantics-lean-differential-spec`, `dxmt9-dxmt9-layer-boundaries-audit`, `dxmt9-verify-lean-semantics` | Raw mouse input coalescing (`winemac.drv`), WindowServer scanout jitter, OS thread-wake slack, and physical photodiode latency. |
