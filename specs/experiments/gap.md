---
type: "Spec Gap"
title: "Experiments Gap"
description: "Implementation and evidence gaps for wild integration experiments."
tags: [specs, gap, experiments]
---

# Experiments Gap

## Detailed performance tracing — partial

[Tracing gaps](harness/tracing/gap.md) own R-HARN-TRACE-1.1–12.6 and R-HARN-8.1.
CPU supply/wait traces and Metal joins provide existing inputs; the unix-owned
Perfetto integration has scoped native/Wine evidence. The default overview and
companion SQLite share experiment/test provenance; guest coverage beyond the
qualified PE point-bracket fixture remains open. REA-guided target probes and a
separate QEMU structural lane have explicit acceptance contracts in the
[tracing spec](harness/tracing/spec.md).

The [external probe contract](harness/tracing/external-probes.md) adds
platform-qualified address/register and CPU-sampling evidence. Linux perf
sources remain optional reference lanes, not macOS collector dependencies.

## Experiments Layer

✅ Structurally complete for the two-lane contract (R-WILD-1.2): the runner,
launcher harness, output layout, verified native-lane sample entries, and the
Wine-lane wild catalogue with its manifest-governed runtime (`R-RT-*`) all
exist.

| Area | Status | Spec |
|---|---|---|
| `experiments/CATALOGUE.toml` + launcher tree scaffolded | ✅ | R-WILD-5.1 |
| Wine-lane launcher harness (`run_experiment.py`, launcher scripts, manifest-selected runtime staging) | ✅ | R-WILD-1.2 (Wine lane), R-RT-* |
| 3DMark05/06 canonical benchmark lanes | ✅ named invocation and bounded `.3dr` artifact capture; runtime evidence remains per lane | R-HARN-RUN-6.1–6.6. One shared preset table defines bounded scene, CPU diagnostic, score, feature, batch, and exhaustive suites for both products; both launchers reject unknown names, preserve raw arguments as an explicit `custom` lane, and `run_experiment.py` records the resolved identity in `result.json:benchmark_lane`. |
| 3DMark06 external experiment lane runtime evidence | ⚠️ GT1/GT2/HDR1/HDR2 render paths qualified; unattended result export remains open | Re-qualification on the unified Metal 4 DirectWireEncode baseline remains open alongside unattended `.3dr` export and CPU1/CPU2 screenshot oracles. |
| Internal backbuffer frame dump + SSIM comparison + `result.json` output | ✅ | R-WILD-2.3, R-WILD-4.1 |
| Bootstrap verified entry: `conf-d3d9-wsi-present` | ✅ | local workflow validation |
| Verified real application entries: `sample-d3d9-basic-hlsl`, `sample-d3d9-tutorial07`, `sample-d3d9-hdr-formats`, `sample-d3d9-dxut-simple`, `sample-d3d9-irrlicht-lights` | ✅ | direct capture, SSIM 1.0000 |
| Initial catalogue from R-WILD-3.1 staged and verified | ✅ | All five required feature groups covered |
| Reference screenshots for initial catalogue entries | ✅ | R-WILD-4.1 |
| Harness script evidence-production contracts (`scripts/tools/`, `scripts/run_apps/`, `scripts/check/`, `scripts/run_suites/`) | ⚠️ | `specs/experiments/harness/requirements.md`, `specs/experiments/harness/spec.md` |
| `replay` domain harness (`scripts/tools/run_3dmark05_mini_replay.py`) | ✅ | R-HARN-REPLAY-2.1–3.8: attachment format recording, degenerate-output self-assertion (`MIN_DISTINCT_RGB_VALUES = 2`), and `--prove-executed` shader mutation execution proof. |
| S.T.A.L.K.E.R. CoP wild benchmark lane | ✅ | Supervised Day cold/warm benchmark runs (`-max-threads 2`, `DXMT_STKCOP_SND_TARGETS=16`) with visual screenshot verification pass on Metal 4 DirectWireEncode. |
