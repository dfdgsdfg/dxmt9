---
type: "Spec Requirements"
title: "Metal 4 Frame Interpolation over HedgehogWSI Requirements"
description: "Normative requirements for two-slot PrevAnchor pinning, half-refresh JIT pacing, dual-tick cadence, and opt-in GPU Optical Flow + MTL4FXFrameInterpolator presentation over the HedgehogWSI async presenter."
tags: [specs, backend, present, frame-interpolation, requirements]
---

# Metal 4 Frame Interpolation over HedgehogWSI Requirements

Extends the decoupled latest-frame asynchronous presenter (`R-BACK-6.17`) and
closed-loop low-latency pacer (`R-BACK-6.18`) defined in
[`../requirements.md`](../requirements.md) to support opt-in 2x frame
interpolation using GPU Optical Flow and `MTL4FXFrameInterpolator` on macOS 26+
Apple Silicon.

---

## Requirements

**R-BACK-6.19** *(Two-slot anchor-pair ring extension.)*
`AsyncLatestFrameRingState` (`src/dxmt9/present/dxmt9_async_present_ring.hpp`)
must support opt-in pinning of the most recently presented frame as a
`PrevAnchor` slot alongside the active `ReadyLatest` / `Presenting` slots:

- Default behavior (`anchorPinningEnabled == false`): `finishPresenting(slot,
  promoteToAnchor)` transitions the slot directly to `Free` regardless of
  `promoteToAnchor`, preserving exact `R-BACK-6.17` single-slot behavior.
- Anchor-pinned behavior (`anchorPinningEnabled == true`):
  - `finishPresenting(slot, promoteToAnchor = true)` promotes a valid,
    same-generation, non-stopped `Presenting` slot to `PrevAnchor` (retiring
    any previously pinned `PrevAnchor` slot to `Free`). If `stopped` or
    `slot.generation != currentGen` or `promoteToAnchor == false`, the slot
    transitions straight to `Free`.
  - `claimFreshestReadyWithAnchor()` atomically transitions `ReadyLatest ->
    Presenting` and returns the latched slot paired with the currently pinned
    same-generation `PrevAnchor` slot whose `serial < readySerial` (or
    `kInvalidSlot` if no valid anchor exists yet, retiring any stale or
    out-of-order anchor to `Free`).
  - `claimFreshestReady(outSerial, outGen)` delegates to
    `claimFreshestReadyWithAnchor()` so single-frame callers observe identical
    semantics.
  - A `PrevAnchor` slot must never be recycled, overwritten, or returned by
    `acquireFreeSlot()` while pinned. At most one `PrevAnchor` slot may exist
    at any time, and it must always be distinct from `readySlot` and
    `presentingSlot`.
  - `bumpGenerationAndRetireReady()`, `requestStop()`, and
    `setAnchorPinningEnabled(false)` must immediately retire any pinned
    `PrevAnchor` slot to `Free`.

**R-BACK-6.20** *(Half-refresh JIT pacing and dual-tick interpolation cadence.)*
`LowLatencyFramePacer` (`src/dxmt9/present/dxmt9_async_present_ring.hpp`) must
support an opt-in half-refresh lock mode paired with a pure dual-tick cadence
helper:

- `configureHalfRefreshLock(bool enabled, double refreshHz)` targets
  `displayPeriodNs = floor(1e9 / safeHz)` and
  `producerPeriodNs = 2 * displayPeriodNs`, where `safeHz` rounds `refreshHz`
  when `24.0 <= refreshHz <= 480.0` and otherwise defaults to `60`.
- When `halfRefreshLocked == true` and `mode != Off`, `observeFrame(...,
  frameElapsedNs)` computes the base `VsyncJit` or `Ema` servo delay and
  refines it via `computeHalfRefreshPacerDelayNs` to combine the residual
  period deficit (`producerPeriodNs - frameElapsedNs`, saturating at `0`) with
  the servo delay, bounded above by
  `min(producerPeriodNs, kHalfRefreshMaxDelayNs)` (`33.33 ms`). Dropped frames,
  resets, or disabling half-refresh lock reset the recommended delay to `0`.
- When `halfRefreshLocked == false` (default), `LowLatencyFramePacer` must
  preserve exact `R-BACK-6.18` behavior.
- `resolveDualTickCadenceNs(anchorReadyNs, refreshHz, gpuFgEstimateNs)` must
  produce strictly monotone dual-tick target timestamps:
  - Tick 0 (`interpolatedPresentNs`, $F_{n-0.5}$):
    `anchorReadyNs + gpuFgEstimateNs`.
  - Tick 1 (`realPresentNs`, $F_n$):
    `interpolatedPresentNs + displayPeriodNs`.

**R-BACK-6.21** *(Opt-in GPU Optical Flow + `MTL4FXFrameInterpolator` pipeline — planned runtime pass.)*
When runtime frame generation is enabled (opt-in, default off):

- `Presenter` synthesizes screen-space motion vectors on the GPU from
  `(prevColorTexture, colorTexture)` (and optionally the captured main depth
  texture) using a lightweight compute Optical Flow pyramid, because D3D9 games
  do not supply motion vectors.
- `Presenter` encodes `MTL4FXFrameInterpolator::encodeToCommandBuffer:` inside
  the presenter path using `(prevColorTexture, colorTexture, motionTexture)`
  (+ optional `depthTexture`) and emits `[F_{n-0.5} -> F_n]` on the dual-tick
  cadence of `R-BACK-6.20` using the single `QOS_CLASS_USER_INTERACTIVE`
  presenter thread.
- Causality and latency offset: synthesis of $F_{n-0.5}$ requires both
  $F_{n-1}$ (`PrevAnchor`) and $F_n$ (`Presenting`), introducing a physical
  offset of approximately `0.5 game frame + optical-flow/FG GPU time`.
  Offsetting this against the `1..2 frame` VSync queue wait eliminated by
  HedgehogWSI late-latch (`R-BACK-6.17`) and half-refresh JIT pacing
  (`R-BACK-6.20`) keeps perceived latency comparable to synchronized VSync
  without claiming zero overhead relative to uncapped immediate presentation.
- Fallback and isolation: On the first frame (no `PrevAnchor`), after a resize
  or generation bump, when `MTL4FXFrameInterpolatorDescriptor` reports
  unsupported hardware/format, or on optical-flow failure, `Presenter` must
  present real frame $F_n$ cleanly without stalling. Game-visible D3D9
  backbuffer dimensions, `GetBackBuffer`, `GetFrontBufferData`, and viewport
  state must remain unchanged.

---

## Formal Verification Obligations

Traceability:
`formal/lean/Dxmt9Semantics/TexturePolicyPresentSemantics.lean`,
`formal/tla/present/AsyncLatestFrameRing.tla`,
`src/dxmt9/pipeline/generated/dxmt9_pipeline_policy_tables.generated.hpp`,
`src/dxmt9/present/dxmt9_async_present_ring.hpp`.

- **F-BACK-6.4** *(Half-Refresh Period, Pacer Bounds & Dual-Tick Cadence — Lean 4)*:
  `halfRefreshDisplayPeriodNs`, `halfRefreshProducerPeriodNs`,
  `computeHalfRefreshPacerDelayNs`, and `dualTickRealPresentNs` MUST be proved
  core-only in `Dxmt9Semantics.TexturePolicyPresent` (`half_refresh_periods_exact_double`,
  `half_refresh_pacer_delay_bounded`, `half_refresh_pacer_reset_or_drop_zero`,
  `half_refresh_pacer_honors_period_deficit`, `dual_tick_cadence_monotone`) and
  reflected byte-exact into `dxmt9_pipeline_policy_tables.generated.hpp`.
  *Exclusions:* OS sleep timer slack, Core Animation display-link jitter, and
  physical photodiode latency remain outside Lean scope.

- **F-BACK-6.5** *(Two-Slot `PrevAnchor` Ring Safety, Liveness & Negative Control — TLA+ / TLC)*:
  `AsyncLatestFrameRing.tla` MUST verify the anchor-pinned mode via
  `AsyncLatestFrameRing.anchor-pin.cfg`,
  `AsyncLatestFrameRing.anchor-pin.progress.cfg`, and negative control
  `AsyncLatestFrameRing.recycle-anchor-slot.counterexample.cfg`, proving
  `SinglePrevAnchorSlot`, `NoRecycleWhileAnchor`,
  `AnchorDistinctFromPresentingAndReady`, `AnchorStrictlyPrecedesReady`,
  `AnchorClearedOnStop`, and weak-fair liveness (`SubmittedEventuallyResolves`,
  `PresentingEventuallyFinishes`, `ReadyEventuallyConsumedOrRetired`).
  *Exclusions:* Optical-flow pixel accuracy, `MTL4FXFrameInterpolator` model
  weights, and HUD/ghosting perception require GPU oracle and wild-run
  qualification.
