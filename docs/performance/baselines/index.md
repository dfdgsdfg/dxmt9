---
domain: baselines
workload: 3DMark05 + 3DMark06 + SFIV + STALKER CoP
title: "Baselines — the reference captures every other experiment compares against"
type: domain-index
status: current
updated: 2026-12-17
source: docs/performance/baselines/baselines-hadron-dequeue-20261217.md, docs/performance/baselines/baselines-hadron-overlay-20261217.md, docs/performance/baselines/baselines-hadron-targeted-20261216.md, docs/performance/baselines/baselines-hadron-arm64-20261216.md, docs/performance/baselines/baselines-pass-planning-20261216.md, docs/performance/baselines/baselines-command-stream-gt1-sfiv-20261216.md, docs/performance/baselines/baselines-cop-command-stream-20261216.md, docs/performance/baselines/baselines-sikarugir10-esync-off-20261215.md, docs/performance/baselines/baselines-sikarugir10-20261215.md, docs/performance/overview.md, docs/performance/baselines/baselines-3dmark06-wined3d.05.md, docs/performance/baselines/baselines-d9vk-moltenvk.06.md, docs/performance/baselines/baselines-sfiv-wined3d.07.md
related: docs/performance/baselines/overview.md; docs/performance/baselines/log.md
---

# Baselines — the reference captures every other experiment compares against

The [2026-12-16 ARM64 Hadron results](baselines-hadron-arm64-20261216.md)
cover all 12 workloads on dxmt9 only.

The [2026-12-15 Sikarugir 10.0 r8 results](baselines-sikarugir10-esync-off-20261215.md)
cover all 12 workloads on dxmt9, DXVK/KosmicKrisp and WineD3D/OpenGL with
ESYNC off. Each backend has seven 3DMark scores, four CoP results and one
partial SFIV overlay average. The 3DMark06 and SFIV display modes differ.

Historical reference: the 2026-08-29 Sikarugir D9VK/MoltenVK baseline records
3DMark05 GT1/GT2/GT3 at `28.769 / 27.041 / 46.576`, 3DMark06
GT1/GT2/HDR1/HDR2 at `16.062 / 19.161 / 46.536 / 17.071`, and SFIV's
240-second overlay average at `46.78` FPS. The Sikarugir and Heroic 11.16
WineD3D SFIV references record `43.80` FPS at 1280x720 and `63.34` FPS at
1280x800, respectively.

## Start Here

- [Current overview](overview.md) - latest conclusion and active gates only.
- [Historical log](log.md) - long-form chronology moved from the old domain root.
- [Performance overview](../overview.md)

## Reference Leaf Documents

- [SFIV worker waits and producer publication](baselines-hadron-dequeue-20261217.md)
  separates empty waits, time after notification and command ingestion, with two
  encoding stalls at local ring growth.
- [Indexed constant overlays and SFIV frame timing](baselines-hadron-overlay-20261217.md)
  compares GT2 and SFIV with the previous candidate and joins producer and
  encoder work by Present ordinal.
- [Targeted Hadron comparison](baselines-hadron-targeted-20261216.md)
  measures indexed constant traffic, pipeline reuse and frame times on
  05 GT2, 06 GT2 and SFIV, alongside saved mtld3d and KosmicKrisp results.
- [CoP producer waits, occlusion history and pass planning](baselines-pass-planning-20261216.md)
  records the single Sikarugir 11 runs after command integration, the
  queue regression and isolated planner costs.

The following three studies preserve measurements from builds with
retired command and query switches. The [Metal comparison](../../research/metal-direct-translation-opportunities.md)
separates their scene results from follow-up diagnostics.

- [Command stream coverage in GT1 and SFIV](baselines-command-stream-gt1-sfiv-20261216.md)
  records the 3DMark05 score, the SFIV measurements before a read fault
  and the use of each option across three workloads.
- [CoP Day with five command stream options](baselines-cop-command-stream-20261216.md)
  compares a single combined run with the saved query policy reference.
- [CoP Day query submission on Sikarugir 11.0 r1](baselines-cop-query-submission-20261215.md)
  covers the selection of adaptive EVENT and grouped OCCLUSION, the late
  scene trade-off and the single-run development comparisons.
- [dxmt9 on ARM64 Hadron 0.4.1](baselines-hadron-arm64-20261216.md)
  covers the README Hadron measurements and the 3DMark06 attempts without a score.
- [Sikarugir 10.0 r8 with ESYNC off](baselines-sikarugir10-esync-off-20261215.md)
  covers the README backend comparison and its limitations.
- [Earlier Sikarugir 10.0 sweep audit](baselines-sikarugir10-20261215.md)
  preserves the initial 44 attempts, corrected CoP fields and missing results.
- [baselines-sfiv-wined3d.07](baselines-sfiv-wined3d.07.md) — 2026-08-29
  WineD3D SFIV 240-second overlay references: Sikarugir at 1280x720 records
  `43.80 FPS`, while Heroic 11.16 at 1280x800 records `63.34 FPS`.
- [baselines-d9vk-moltenvk.06](baselines-d9vk-moltenvk.06.md) — 2026-08-29
  Sikarugir D9VK async plus patched MoltenVK D3D9 reference across 3DMark05,
  3DMark06, and SFIV; stack identity, observer, resolution, and cache policy are
  explicit.
- [baselines-3dmark06-wined3d.05](baselines-3dmark06-wined3d.05.md) —
  2026-08-26 pristine Sikarugir and Heroic 11.16 WineD3D graphics-only
  baselines; builtin OpenGL identity proven, with 1280x800 and result-source
  limitations explicit.
