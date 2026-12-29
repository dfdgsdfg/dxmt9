---
type: "Spec"
title: "Metal 4 Frame Interpolation over HedgehogWSI Spec"
description: "Architecture, state machine, dual-tick pacing sequence, latency budget, ownership, and formal verification mapping for GPU Optical Flow + MTL4FXFrameInterpolator over the HedgehogWSI async presenter."
tags: [specs, backend, present, frame-interpolation, spec]
---

# Metal 4 Frame Interpolation over HedgehogWSI Spec

This specification defines the architecture and verified primitives satisfying
[`requirements.md`](requirements.md) (`R-BACK-6.19`–`6.21`,
`F-BACK-6.4`–`6.5`).

---

## 1. Architecture Overview

The frame interpolation path layers onto `dxmt9`'s existing HedgehogWSI-inspired
decoupled latest-frame presenter
(`src/dxmt9/present/policy/dxmt9_async_present_ring.hpp`,
`src/dxmt9/present/async/dxmt9_async_presenter.mm`, and
`src/dxmt9/present/wsi/dxmt9_presenter.mm`; see [present/spec](../present/spec.md)):

1. **Two-slot anchor-pair ring (`R-BACK-6.19`)**: Extends
   `AsyncLatestFrameRingState` with a single pinned `PrevAnchor` state so the
   previous presented color frame ($F_{n-1}$) and the newly latched frame
   ($F_n$) remain resident and immutable while Optical Flow and
   `MTL4FXFrameInterpolator` execute.
2. **Half-refresh JIT pacer & dual-tick cadence (`R-BACK-6.20`)**: Locks
   producer frame spacing to `2 * displayPeriodNs` (e.g. `60 fps` producer on
   `120 Hz` ProMotion) while scheduling `[F_{n-0.5}, F_n]` one display period
   apart.
3. **GPU Optical Flow + `MTL4FXFrameInterpolator` pass (`R-BACK-6.21`, planned)**:
   Synthesizes motion vectors on the GPU inside `Presenter` before encoding
   `MTL4FXFrameInterpolator::encodeToCommandBuffer:`.

---

## 2. `AsyncLatestFrameRingState` Anchor-Pin State Machine

```mermaid
stateDiagram-v2
  [*] --> Free
  Free --> Acquired: acquireFreeSlot()
  Acquired --> Submitted: markSubmitted()
  Acquired --> Free: cancelAcquired()
  Submitted --> ReadyLatest: completeSubmitted(ok && gen == currentGen && serial > latestPublished)
  Submitted --> Free: completeSubmitted(error / stale gen / stale serial / stopped)
  ReadyLatest --> Free: superseded / bumpGenerationAndRetireReady() / requestStop()
  ReadyLatest --> Presenting: claimFreshestReadyWithAnchor()
  Presenting --> Free: finishPresenting(slot, promoteToAnchor=false or !anchorPinningEnabled)
  Presenting --> PrevAnchor: finishPresenting(slot, promoteToAnchor=true && anchorPinningEnabled)
  PrevAnchor --> Free: next slot promoted / bumpGenerationAndRetireReady() / requestStop() / setAnchorPinningEnabled(false)
```

Key invariants enforced in both C++ (`DXMT9_ASSERT`) and TLA+
(`AsyncLatestFrameRing.tla`):

- At most one slot occupies `ReadyLatest`, at most one occupies `Presenting`,
  and at most one occupies `PrevAnchor`.
- `PrevAnchor` is strictly disjoint from `ReadyLatest` and `Presenting`.
- Whenever both `PrevAnchor` and `ReadyLatest` exist,
  `slotSerial[prevAnchor] < slotSerial[ready]` and both share `currentGen`.
- Disabling anchor pinning, resizing (`bumpGenerationAndRetireReady`), or
  stopping (`requestStop`) immediately returns `PrevAnchor` to `Free`.
- With `kSlotCount = 5`, pinning 1 `PrevAnchor` leaves 4 slots available for
  concurrent `Acquired` / `Submitted` / `ReadyLatest` / `Presenting` work.

---

## 3. Half-Refresh JIT & Dual-Tick Cadence Sequence

```mermaid
sequenceDiagram
  participant Game as "Game / Producer"
  participant Pacer as "LowLatencyFramePacer (1/2 Hz Lock)"
  participant Ring as "AsyncLatestFrameRingState"
  participant Pres as "Presenter Thread (QOS_USER_INTERACTIVE)"
  participant Disp as "120 Hz Display"

  Note over Game,Disp: Example: 120 Hz display (displayPeriodNs = 8.33 ms, producerPeriodNs = 16.67 ms)
  Pacer->>Game: Sleep residual deficit + clamped JIT delay
  Game->>Ring: Render F_n into Acquired slot -> Submitted
  Ring-->>Pres: MTL4CommitFeedback completes F_n -> ReadyLatest
  Pres->>Ring: claimFreshestReadyWithAnchor() -> (PrevAnchor=F_{n-1}, Presenting=F_n)
  Pres->>Pres: GPU Optical Flow(F_{n-1}, F_n) + MTL4FXFrameInterpolator
  Pres->>Disp: Tick 0 (anchorReadyNs + gpuFgEstimateNs): present F_{n-0.5}
  Pres->>Disp: Tick 1 (Tick 0 + displayPeriodNs): present F_n
  Pres->>Ring: finishPresenting(F_n, promoteToAnchor=true) -> PrevAnchor=F_n (retires F_{n-1})
```

---

## 4. Latency Budget Model (`60 fps -> 120 Hz` 2x Example)

| Mode | Typical Queue Wait | Interpolation Offset | Relative End-to-End Feel |
|---|---|---|---|
| Synchronous VSync (`60 fps`) | `16.7–33.3 ms` (1–2 queued frames) | `0 ms` | Baseline synchronized |
| HedgehogWSI + `lowLatencyPacer` + 2x FG | Minimized via JIT pre-acquire + late-latch | `~8.33 ms` (0.5 game frame) + `~1–2 ms` Optical Flow / FG GPU | Comparable or lower than standard VSync with 2x smoothness |
| Uncapped Immediate + HedgehogWSI (no FG) | Near-zero | `0 ms` | Lowest possible latency (FG cannot reduce below this) |

Frame interpolation cannot eliminate the causal `~0.5 game frame + GPU` cost
relative to an already zero-queue uncapped immediate path; it offsets that cost
against the swapchain buffering delay normally paid under synchronized VSync.

---

## 5. Ownership Boundaries

| Component | Owner | Responsibility |
|---|---|---|
| `AsyncLatestFrameRingState` | `src/dxmt9/present/policy/dxmt9_async_present_ring.hpp` | Mutex/CV-bounded slot lifecycle, `PrevAnchor` pinning, monotonic serial guard, generation retirement. |
| `LowLatencyFramePacer` | `src/dxmt9/present/policy/dxmt9_present_pacer.hpp` | Closed-loop `VsyncJit`/`Ema` servo, half-refresh period lock, `resolveDualTickCadenceNs`. |
| `AsyncPresenter` / `Presenter` (planned `R-BACK-6.21`) | `src/dxmt9/present/async/dxmt9_async_presenter.mm`, `src/dxmt9/present/wsi/dxmt9_presenter.mm` | Optical Flow pyramid, `MTL4FXFrameInterpolator` lifecycle, single drawable owner, dual-tick blit/present, clean fallback. |
| D3D9 frontend / recorder | `src/d3d9/pe/` | Unchanged; never sees interpolated frames or modified backbuffer dimensions. |

---

## 6. Formal Verification & Reflection Mapping

| Contract | Lean 4 / TLA+ Model | Reflected Header & Production Owner | Grounding & Exclusions |
|---|---|---|---|
| `R-BACK-6.19`, `F-BACK-6.5` | `formal/tla/present/AsyncLatestFrameRing.tla` (`anchor-pin.cfg`, `anchor-pin.progress.cfg`, `recycle-anchor-slot.counterexample.cfg`) | `src/dxmt9/present/policy/dxmt9_async_present_ring.hpp` (`AsyncLatestFrameRingState`) | Covered by `dxmt9-present-qol-spec`; mutex/CV OS fairness excluded from TLC. |
| `R-BACK-6.20`, `F-BACK-6.4` | `formal/lean/Dxmt9Semantics/TexturePolicyPresentSemantics.lean` (`halfRefreshDisplayPeriodNs`, `halfRefreshProducerPeriodNs`, `computeHalfRefreshPacerDelayNs`, `dualTickRealPresentNs`) | `src/dxmt9/metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp`, `src/dxmt9/present/policy/dxmt9_present_pacer.hpp` (`LowLatencyFramePacer`, `resolveDualTickCadenceNs`) | Zero-drift `--check --lean` + `dxmt9-present-qol-spec`; OS timer slack excluded. |
| `R-BACK-6.21` | Runtime integration (planned) | `src/dxmt9/present/async/dxmt9_async_presenter.mm`, `src/dxmt9/present/wsi/dxmt9_presenter.mm` | Open gap tracked in [`gap.md`](gap.md). |
