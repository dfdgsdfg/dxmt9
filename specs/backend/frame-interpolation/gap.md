---
type: "Spec Gap"
title: "Frame Interpolation Gaps"
description: "Implementation and qualification gaps for GPU Optical Flow + MTL4FXFrameInterpolator over HedgehogWSI."
tags: [specs, gap, backend, frame-interpolation]
---

# Frame Interpolation Gaps

Domain-owned implementation and evidence gap tracker for
[`requirements.md`](requirements.md) and [`spec.md`](spec.md). Use the
[backend gap rollup](../gap.md) and [root gap index](../../gap.md) for
cross-domain status.

| Area | Status | Details / missing work | Requirements |
|---|---|---|---|
| GPU Optical Flow compute pyramid | open | Add lightweight Metal 4 compute optical flow shader synthesizing screen-space `motionTexture` from `(prevColorTexture, colorTexture)`. | `R-BACK-6.21` |
| `MTL4FXFrameInterpolator` integration in `Presenter` | open | Wire `MTL4FXFrameInterpolatorDescriptor` / `newFrameInterpolatorWithDevice:compiler:`, dual-tick `[F_{n-0.5}, F_n]` submission on the presenter thread, optional depth texture feed, and clean fallback on first frame / resize / unsupported hardware. | `R-BACK-6.21` |
| Runtime configuration knob (`dxmt9.frameGen`) | open | Add opt-in config/env plumbing (default off) and `HudOverlay` status indicator. | `R-BACK-6.21` |
| UI/HUD separation heuristic & 120 Hz ProMotion qualification | open | Mitigate ghosting on composited D3D9 HUD/text and capture observer-off visual, pacing, and latency qualification on 120 Hz ProMotion titles. | `R-BACK-6.21` |
