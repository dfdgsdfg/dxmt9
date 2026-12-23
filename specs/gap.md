---
type: "Spec Gap Index"
title: "Spec Gap Overview"
description: "Root overview for domain-owned implementation and evidence gaps."
tags: [specs, gap, index]
---

# Spec Gap Overview

Project-level gap index. Detailed rows live in each domain's `gap.md`; structural history lives in each domain's `log.md`.

## Domain Overview

| Domain | Status | Current gap | Log | Scope |
|---|---|---|---|---|
| Architecture | partial | [architecture/gap](architecture/gap.md) | [architecture/log](architecture/log.md) | DirectWireEncode over Shared-Ring, WoW64 low-4GB pool, ARM64/ARM64EC readiness, and module boundaries. |
| D3D9 | partial | [d3d9/gap](d3d9/gap.md) | [d3d9/log](d3d9/log.md) | Frontend COM/API, state, resources, queries, shader IR/AIR, and WSI-facing behaviour. |
| Backend | partial | [backend/gap](backend/gap.md) | [backend/log](backend/log.md) | Metal 4 DirectWireEncode over Shared-Ring, pass lowering, resources, UMA lifetime, and encoder lifecycle. |
| Configuration | partial | [configuration/gap](configuration/gap.md) | [configuration/log](configuration/log.md) | Runtime config (`dxmt9.conf`), `DXMT9_CONFIG`, per-app profiles, and log/cache paths (`R-CFG-*`). |
| Deployment | partial | [deploy/gap](deploy/gap.md) | [deploy/log](deploy/log.md) | Wine PE / `winemetal_dxmt9.*` builtin and app-local deployment. |
| Verification | partial | [verification/gap](verification/gap.md) | [verification/log](verification/log.md) | Meta-verification (`R-VERIF-41` workspace/CI/binding), 466-config TLA+ suite (`36`-model offline tri-oracle + live TLC verification), Lean 4 (`556` semantic + `88` formal/state + ring theorems, `16` zero-drift Lean generated headers / `24` total `.generated.*` artifacts), Direct AIR + MSL AGX audit, and cost-guided discovery. |
| Tests | partial | [tests/gap](tests/gap.md) | [tests/log](tests/log.md) | Generated scenario coverage and replay, native tests, shader corpus and Wine D3D9 conformance (`268/268`). |
| Tracing | partial | [tracing/gap](tracing/gap.md) | [tracing/log](tracing/log.md) | Engine-integrated Perfetto, clock/identity joins, artifact retention, external probes, and observer qualification. |
| Experiments | partial | [experiments/gap](experiments/gap.md) | [experiments/log](experiments/log.md) | Wild benchmark/experiment coverage and harness evidence contracts. |
| Benchmarks | partial | [benchmarks/gap](benchmarks/gap.md) | [benchmarks/log](benchmarks/log.md) | `dxmt9-bench` repeatability, GPU/live bridge workloads, committed baselines, and regression gates. |
| D3D8 | not started | [d3d8/gap](d3d8/gap.md) | [d3d8/log](d3d8/log.md) | D3D8 shim implementation and evidence gaps. |
| D3D7 / DirectDraw 7 | not started | [d3d7/gap](d3d7/gap.md) | [d3d7/log](d3d7/log.md) | D3D7 / DirectDraw shim implementation and evidence gaps. |
| Winemetal | partial | [winemetal/gap](winemetal/gap.md) | [winemetal/log](winemetal/log.md) | Upstream surface Unix-call / owned-layer WSI targets, retired ExtEscape compatibility, lifetime, and Wine matrix evidence. |

## Detailed Inventories

- [D3D9 API coverage inventory](d3d9/gap_d3d9.md) - per-item D3D9 API coverage matrix.
- [Wine D3D9 test inventory](tests/gap_d3d9_wine_test.md) - Wine `d3d9/tests/*` oracle coverage matrix.

## Update Rule

Update the owning domain `gap.md` when a requirement is partial, missing, or newly evidenced. Keep `gap.md` limited to concise active gaps; update this root index only when domain ownership, overall status, or navigation changes.
