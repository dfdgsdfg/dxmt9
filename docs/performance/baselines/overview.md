---
domain: baselines
workload: 3DMark05 + 3DMark06 + SFIV + STALKER CoP
title: "Baselines — the reference captures every other experiment compares against - Current Overview"
type: domain-overview
status: current
updated: 2026-12-17
source: docs/performance/baselines/baselines-hadron-dequeue-20261217.md, docs/performance/baselines/baselines-hadron-overlay-20261217.md, docs/performance/baselines/baselines-hadron-targeted-20261216.md, docs/performance/baselines/baselines-hadron-arm64-20261216.md, docs/performance/baselines/baselines-pass-planning-20261216.md, docs/performance/baselines/baselines-sikarugir10-esync-off-20261215.md, docs/performance/baselines/baselines-sikarugir10-20261215.md, docs/performance/baselines/log.md, docs/performance/overview.md, docs/performance/baselines/baselines-3dmark06-wined3d.05.md, docs/performance/baselines/baselines-d9vk-moltenvk.06.md, docs/performance/baselines/baselines-sfiv-wined3d.07.md
related: docs/performance/baselines/index.md; docs/performance/baselines/log.md
---

# Baselines — the reference captures every other experiment compares against - Current Overview

> Current, compact view for this performance domain. Historical detail from the former
> top-level `baselines.md` overview is preserved in [log](log.md). Domain landing: [index](index.md).

## Scope

This domain owns external renderer references (WineD3D, D9VK/MoltenVK, and
DXVK/KosmicKrisp) across 3DMark05, 3DMark06, Street Fighter IV, and CoP that serve as
cross-implementation denominators for the current Metal 4 / DirectWireEncode
runtime. Historical pre-DirectWire dxmt9 single-run sweeps were retired; see
[Performance overview](../overview.md) for current baselines.

## Sikarugir 11 follow-up

The [pass planning study](baselines-pass-planning-20261216.md)
found that most of the extra elapsed time in long late CoP frames
occurred between Present return and BeginScene. The producer used only
0.20 ms of CPU on average in the wider bracket. Keep grouped OCCLUSION
and the 512-record cut. The planner shortcuts reduced isolated CPU costs.
GT1 scored 35.37 FPS and SFIV averaged 70.48 FPS over its first 14,000
positive samples before the known fault. The final query and pass-close
fixes followed those runs. Their game impact is still unknown. These
single observations leave the cross-renderer reference sweep unchanged.

## Targeted Hadron comparison

The [SFIV queue measurement](baselines-hadron-dequeue-20261217.md) found
5.075 ms more ordinary empty-queue wait in the slowest 5% of the fixed
window. The producer took 5.009 ms longer to reach the next `BeginScene`
after recorder settlement. Post-notification time grew by only 0.004 ms.
Two encoding stalls coincided with local ring growth. Measure producer
thread states and the work following growth before changing queue policy.
The one instrumented run scored 119.81 FPS.

The [indexed overlay follow-up](baselines-hadron-overlay-20261217.md)
reduced CPU shadow copies per encoded Present by 58.65% on 05 GT2 and
83.00% on SFIV. The game scores changed by −0.34% and −0.21% in one run
each. In SFIV's 4,020-interval window the slowest 5% spent 4.42 ms longer
in worker dequeue on average. Command ingestion and empty-queue waits
remain combined in that measurement.

The [05 GT2, 06 GT2 and SFIV comparison](baselines-hadron-targeted-20261216.md)
found 24–43% fewer constant bytes written to the shared ring per Present
and more local constant uploads. The three game scores changed by +0.15%,
+0.36% and −0.79% in one run each. The SFIV high-traffic window showed
longer slow frames. Keep the existing published scores until the effect
of local uploads and submission timing is better understood.

## Latest Sweep

The [2026-12-16 ARM64 Hadron runs](baselines-hadron-arm64-20261216.md) cover the same
12 scenes on dxmt9. The targeted comparison above also includes saved
Hadron results from mtld3d v0.19.1 and DXVK/KosmicKrisp.

The [2026-12-15 Sikarugir 10.0 r8 runs](baselines-sikarugir10-esync-off-20261215.md)
used `WINEESYNC=0`. In these single runs dxmt9 recorded the highest average
FPS in all three 3DMark05 scenes at 1024x768. DXVK/KosmicKrisp recorded the
highest averages in all four CoP scenes at 1280x720. The 3DMark06 and SFIV
runs used 1280x720 on dxmt9 and 1280x800 on the comparison backends. SFIV
values come from the on-screen average about 272 seconds into each run.

The [earlier sweep audit](baselines-sikarugir10-20261215.md) documents
the original 44 attempts, including 20 with no usable result. The current
tables use the subsequent ESYNC-off measurements throughout.

## Historical Reference Conclusions

| # | Hypothesis | Verdict | Evidence |
|---|---|---|---|
| H17 | One WineD3D result can stand in for the current 3DMark06 renderer comparison | rejected as an aggregate; accepted as per-runtime, per-scene baselines | [baselines-3dmark06-wined3d.05](baselines-3dmark06-wined3d.05.md) records Sikarugir at GT1 `15.976`, GT2 `18.897`, HDR1 `37.620`, HDR2 `15.577`, and Heroic 11.16 at `14.945`, `16.542`, `29.688`, `13.636` official FPS. Both WineD3D runs use 1280x800 and the same official observer; Heroic is `6.5-21.1%` lower. Their mode and observer still differ from dxmt9's 1280x720 frame sampling, so no strict dxmt9 percentage is assigned. |
| H18 | A D3D9 Vulkan-to-Metal reference can be represented by generic Sikarugir DXVK | rejected; accepted as a D9VK-specific reference lane | [baselines-d9vk-moltenvk.06](baselines-d9vk-moltenvk.06.md) identifies Sikarugir D9VK `v1.10.3-20250511` plus patched MoltenVK `v1.2.10`, proves the x86 path with a pixel oracle, and records 3DMark05, 3DMark06, and SFIV. D9VK trails on all three 3DMark05 scenes but leads the Sikarugir WineD3D 3DMark06 scenes by `0.5-23.7%`; observer and mode differences keep this a per-workload reference rather than one aggregate ordering. |
| H19 | SFIV lacks runtime-qualified WineD3D references | rejected | [baselines-sfiv-wined3d.07](baselines-sfiv-wined3d.07.md) records `43.80 FPS` under Sikarugir at 1280x720 and `63.34 FPS` under Heroic 11.16 at 1280x800 from the 240-second SFIV overlay. D9VK records `46.78` at 1280x800 under Sikarugir; runtime, mode, and observer differences prevent one aggregate renderer ordering. |

## Current Navigation

- [Domain index](index.md)
- [Historical log](log.md)
- [Performance overview](../overview.md)

## Reference Leaf Documents

- [baselines-sfiv-wined3d.07](baselines-sfiv-wined3d.07.md) — current
  Sikarugir and Heroic 11.16 WineD3D SFIV references, including the Heroic
  GStreamer plugin-view stability condition.
- [baselines-d9vk-moltenvk.06](baselines-d9vk-moltenvk.06.md) — current
  Sikarugir D9VK/MoltenVK D3D9 reference across 3DMark05, 3DMark06, and SFIV.
- [baselines-3dmark06-wined3d.05](baselines-3dmark06-wined3d.05.md) —
  current pristine Sikarugir and Heroic 11.16 WineD3D 3DMark06 graphics
  baselines.
