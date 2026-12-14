---
type: "Spec Gap"
title: "Experiments Gap"
description: "Implementation and evidence gaps for wild integration experiments."
tags: [specs, gap, experiments]
---

# Experiments Gap

Domain-owned gap tracker for wild integration experiments (`experiments/`). Rollup: [root gap index](../gap.md). Tracing collector/clock/probe gaps are owned by [tracing gaps](../tracing/gap.md).

## Active Experiment Gaps

| Area | Status | Missing work / evidence | Requirements |
|---|---|---|---|
| 3DMark06 DirectWire re-qualification & unattended export | partial | Re-qualify GT1/GT2/HDR1/HDR2/CPU1/CPU2 screenshot oracles and unattended `.3dr` export on the unified Metal 4 DirectWireEncode baseline (`3DMark05/06` preset launchers exist). | `R-HARN-RUN-6.1`–`6.6`, `R-WILD-*` |
| Harness script evidence-production contracts | partial | Complete verification/qualification coverage against [harness requirements](harness/requirements.md) and [harness spec](harness/spec.md) across `scripts/{perf,tracing,tools,run_apps,check,run_suites}/`. | `R-HARN-*` |
