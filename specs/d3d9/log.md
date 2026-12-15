---
type: "Spec Log"
title: "D3D9 Log"
description: "Accepted architectural decisions for the D3D9 frontend."
tags: [specs, log, d3d9]
---

# D3D9 Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-12-15] decision | Schedule early query submission from PE poll history

- Context: Successful early submissions remove the stalls that trained a rolling EVENT window. Adjacent visibility queries compete for the same submission opportunity, while an isolated query can benefit from an immediate cut.
- Decision: Keep EVENT qualification for the device epoch and suspend early submission during quiet periods. Group adjacent OCCLUSION queries within a writer and allow one optional cut between published Presents. Leave result publication and completion checks with their existing owners.
- Consequences: Applications share one default without game profiles. Grouping can delay an isolated result, so ordinary FLUSH must still make progress without a later draw. Independent overrides allow comparison of the two costs.
- References: [PE query submission](queries/spec.md#31-pe-submission-hints-r-core-115g), [CoP Day comparison](../../docs/performance/baselines/baselines-cop-query-submission-20261215.md)
