---
type: "Spec Log"
title: "Specifications Log"
description: "Root-level architectural decision log for durable spec governance."
tags: [specs, log]
---

# Specifications Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for the root gap index and [index](index.md) for topic navigation.

## [2026-07-08] decision | Adopt domain-owned spec quad and standardize spec.md naming

- Context: A monolithic root gap tracker conflated domain status with cross-project rollups, and `design.md` filenames were ambiguous alongside implementation artifacts.
- Decision: Partition spec topics under `specs/<domain>/` with domain-owned `requirements.md`, `spec.md`, `gap.md`, and `log.md`, standardize `spec.md` in place of `design.md`, extract D3D9 API and Wine test inventories into dedicated companion files, and keep YAML frontmatter on durable specs while leaving `plan.md` local-only.
- Consequences: Topic ownership stays localized without shrinking root [gap](gap.md) readability; existing `specs/tests/gap.md:36` and inventory pointers remain stable across edits.

## [2026-12-12] decision | Enforce uniform topic layout and mechanical spec hygiene audits

- Context: Sidecar specs outside standard filenames and flat pre-reorganization `src/d3d9/`/`src/dxmt9/` paths caused stale links and drift in `specs/index.md`.
- Decision: Normalize sidecar docs into standard topic subdirectories (`specs/architecture/`, top-level `specs/tracing/`) and gate frontmatter keys, standard filenames, relative Markdown links, index coverage, and untracked `plan.md` files in `audit_specs_hygiene.py`.
- Consequences: Spec-tree structural drift fails CI automatically; new topics must register in [index](index.md) and follow standard filenames.
