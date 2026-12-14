---
type: "Spec Log"
title: "Experiments Log"
description: "Accepted architectural decisions for wild experiments and harness governance."
tags: [specs, log, experiments]
---

# Experiments Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-07-29] decision | Retire obsolete requirement IDs with non-reused tombstones (R-RT-7.3)

- Context: Removing the sole exploratory commercial app entry that required a non-vanilla Wine exception left `R-RT-7.3` with no subject, and no precedent existed for retiring an obsolete ID without breaking requirement stability.
- Decision: Retain retired requirement IDs in place with a `*(Retired <date>. ID retained, not reused.)*` tombstone summarizing what was retired and which general mechanisms survive, never renumbering neighboring IDs or reusing retired IDs.
- Consequences: Keeps traceability links and requirement numbers stable across specs and tests; established the repository-wide tombstone convention codified in `documentation_spec.rules.md`.
- References: [runtime/requirements](runtime/requirements.md)
