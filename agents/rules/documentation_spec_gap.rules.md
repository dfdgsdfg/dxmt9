---
description: Known gap authoring rules for concise active-only divergence tracking in specs/**/gap.md
paths:
  - "specs/**/gap.md"
  - "specs/gap.md"
  - "specs/**/gap_*.md"
globs: "specs/**/gap*.md"
alwaysApply: false
---

# Known Gaps (`gap.md`)

Read the [spec authoring router](documentation_spec.rules.md) alongside this rule.

**Purpose:** commit a concise snapshot of verified, **currently open** differences between accepted `requirements.md`/`spec.md` contracts and current implementation or qualification evidence. `gap.md` is not a delivery plan, run log, or history of closed work.

## Rules

- **Require both sides:** every gap row must identify the requirement/spec expectation (`Requirements` column) and the current implementation/evidence shortfall (`Missing work / evidence`). Unverified wishes or future feature ideas without a spec requirement are not gaps.
- **Active only:** remove a row (or the gap table) once implementation and verification close the divergence. Git history preserves completed work; qualifying architectural changes belong in [log.md](documentation_spec_decisions.rules.md), not in closed `gap.md` rows.
- **Concise cells:** keep table rows telegraphic (`<= 500` characters per row). Link to code paths + symbols or specs rather than pasting run logs, test counts, SHA-256 digests, FPS histories, or long prose essays.
- **Allowed active statuses:** `partial`, `not started`, `ongoing`, `optional`, `implemented (bounded)`, or symbol markers (`⚠️`, `❌`) when scoping remaining sub-items. Avoid closed markers (`✅`, `done`, `closed`, `resolved`, `complete`, `completed`, bare `implemented`) in `gap.md` `Status` cells.
- **Root vs. topic ownership:** update the owning `specs/<topic>/gap.md` whenever a spec adds a requirement that is not fully implemented or evidenced. Keep `specs/gap.md` strictly as a root domain rollup.
- **Special coverage inventories:** detailed per-item matrices live in [specs/d3d9/gap_d3d9.md](../../specs/d3d9/gap_d3d9.md) (keep section headings `§A`–`§D` intact for code/test citations, listing non-`✅` items concisely) and auto-generated `specs/tests/gap_d3d9_wine_test.md` (do not hand-edit). Keep `specs/tests/gap.md` at `>= 36` lines for `tests/conformance/d3d9/MANIFEST.toml` line references.
- **Automated audit:** `scripts/check/audit_specs_hygiene.py` warns on `gap*.md` rows `> 500` chars and on closed `Status` values in topic `gap.md` files (`--strict-gaps` promotes warnings to errors).

## `gap.md` vs. `plan.md` vs. `log.md`

| Artifact | Answers | Lifetime |
|---|---|---|
| `gap.md` | What currently does not match the accepted spec or lacks evidence? | Active until closed; deleted/trimmed on resolution |
| `plan.md` | In what order and batches will code change next? | Local gitignored work session only |
| `log.md` | Why did the project choose a durable contract or architecture? | Append-only immutable ADR record |

## Anti-Patterns

- Keeping `✅` / `implemented` / `closed since authoring` victory logs inside `gap.md`.
- Copying per-commit test pass counts, SHA-256 hashes, ignored `experiments/output/` logs, or `Methodology` command blocks.
- Backlog items without a requirement contract, TODO checkboxes, ETAs, assignees, or step-by-step patches.
- Hiding TODOs in `requirements.md` or `spec.md` instead of tracking them in `gap.md`.
