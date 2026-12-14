---
description: Local gitignored implementation plan structure, task DAG, file-conflict matrix, and batch verification gates
paths:
  - "specs/**/plan.md"
  - "specs/**/*.plan.md"
globs: "specs/**/*plan.md"
alwaysApply: false
---

# Implementation Plans (`plan.md`)

Read the [spec authoring router](documentation_spec.rules.md) alongside this rule.

Plans stage execution for spec-driven work. They are **local-only and gitignored** so they can be regenerated or discarded without polluting durable spec history. Do **not** commit `specs/**/plan.md` or `specs/*.plan.md` (`audit_specs_hygiene.py` rejects tracked plan files).

## Naming and Location

| Pattern | Use When |
|---|---|
| `specs/<topic>/plan.md` | Plan belongs to a single spec topic |
| `specs/<scope>.plan.md` | Cross-cutting refactor spanning multiple topics |

Both patterns match `.gitignore`; do not invent a third naming convention.

## Required Sections (in Order)

1. **Goal + Architecture** — one paragraph stating what is built and linking `requirements.md` / `spec.md` without restating them.
2. **Task DAG** — Mermaid `flowchart TD` (or `graph LR` for linear pipelines) showing tasks, dependencies, and parallel batches with `classDef` fill colors and file names in node labels.
3. **File / Resource Matrix** — table or graph marking `W` (write) and `r` (read) per file proving no two parallel tasks share a `W`.
4. **Per-Task Scaffolds** — files affected, concrete steps, exact Meson/TLA verification command, and commit message.
5. **Verification Gates** — final builds, native/TLA/audit suites, and conformance/performance checks (including `audit_specs_hygiene.py --strict-gaps` if specs changed).
6. **Anti-Goals / Out of Scope** — explicit exclusions to prevent agent scope drift.

## Artifact Boundaries

| Doc | Holds | Lifetime |
|---|---|---|
| `plan.md` | Execution staging, DAG, file matrix, batch gates | Single round; discarded after merge |
| `requirements.md` | Numbered normative contracts (`R-*`) | Permanent |
| `spec.md` | Durable ownership, ordering, ABI, verification mapping | Permanent |
| `gap.md` | Verified open mismatches / missing evidence | Active until closed |
| `log.md` | Accepted ADR decisions and rationale | Append-only permanent |

Promote durable rules discovered during execution into `spec.md`, new mismatches into `gap.md`, and qualifying architectural choices into `log.md` before discarding `plan.md`.
