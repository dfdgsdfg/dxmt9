---
description: Accepted ADR decision log thresholds, append-only entries, and supersession rules for specs/**/log.md
paths:
  - "specs/**/log.md"
  - "specs/log.md"
globs: "specs/**/log.md"
alwaysApply: false
---

# Decision Logs (`log.md`)

Read the [spec authoring router](documentation_spec.rules.md) alongside this rule.

**Purpose:** preserve the rationale for significant, accepted architecture and contract decisions without turning `requirements.md` or `spec.md` into a chronological diary. `log.md` is an append-only, ADR-inspired decision log with newest entries at the bottom.

Write at the level of **behavior contracts, PE/unix/Metal ownership boundaries, wire/ABI architecture, lifetime invariants, and durable operational trade-offs** — decisions that remain meaningful even when individual functions or classes are renamed. Code-level implementation choices, branch caveats, caller assumptions, and local refactoring rationale belong in the [commit body](codebase_git.rules.md#commit-body-optional), not in `log.md`. Never duplicate the same narrative across both.

Preserve accepted entries. When a decision changes, append a new entry citing `- Supersedes:` rather than rewriting or deleting earlier entries (typo and broken-link fixes excepted). A topic `log.md` MAY contain only its YAML frontmatter, `# Title`, and intro line when no decision meets the threshold below; never invent filler entries.

## Decision Threshold

Append an entry only when **all three** hold:

1. **Accepted:** a choice was committed, not merely proposed or explored.
2. **Durable impact:** the choice materially affects behavior contracts, PE/unix/Metal boundaries, dependency direction, resource/queue lifetime, compatibility scope, verification invariants, or performance architecture.
3. **Non-obvious rationale:** a future maintainer could reasonably ask *"why was this approach chosen over another?"*

Record **one decision per entry** (e.g., resolving a `Q-*` question with `Resolves Q-...`, choosing an ABI/wire/lifetime architecture over alternatives, retiring an obsolete contract, or superseding a prior decision).

### Do NOT Log

- File creation, deletion, moves, codegen updates, or formatting/hygiene sweeps.
- Test counts, TLA+ config counts, benchmark FPS numbers, CI status, or routine verification runs.
- Unresolved investigations or rejected/open alternatives without a decision (put in `Open Questions` or `researches/`).
- Restatements of behavior already explicit in `requirements.md`, `spec.md`, or source code.
- Boilerplate `"Added this domain log..."` entries.

## Decision Entry Grammar

Each entry uses a mechanically checked H2 heading in chronological order (oldest first, newest at the bottom) followed by three required concise bullets:

```markdown
## [YYYY-MM-DD] decision | <Accepted decision title>

- Context: <requirement, constraint, or conflict that forced a choice>
- Decision: <accepted choice in active voice>
- Consequences: <benefit, cost, risk, or follow-up invariant>
- Supersedes: <optional link or date+title of the replaced decision>
- References: <optional spec/research/PR/commit anchor>
```

- `Context`, `Decision`, and `Consequences` are **REQUIRED** and must be non-empty.
- `scripts/check/audit_specs_hygiene.py` enforces this heading grammar, ascending chronological dates, absence of stray bullets outside `## [YYYY-MM-DD] decision | ...` entries, and the three required bullets.
- Frontmatter uses `type: "Spec Log"` with standard keys (`type`, `title`, `description`, `tags`).

## Example File

```markdown
---
type: "Spec Log"
title: "D3D9 Log"
description: "Accepted architectural decisions for the D3D9 frontend."
tags: [specs, log, d3d9]
---

# D3D9 Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.
```
