---
description: Commit message conventions and the ADR abstraction boundary between commit bodies and specs/**/log.md
paths:
  - "**/*"
alwaysApply: false
---

# Git Commit Conventions

## Subject Line

Use concise conventional subjects matching repository history:

- `<type>(<scope>): <imperative summary>` (e.g., `metal4,resources: ...`, `refactor(boundaries): ...`, `docs(specs): ...`)
- Keep the subject concise and focused on the logical change rather than file lists.

## Commit Body (Optional)

For non-trivial code or design changes, prefer a concise ADR-style body grounded in the changed implementation (skip the body for simple, self-explanatory edits):

```text
<type>(<scope>): <summary>

- Context: Code path, bug, invariant, or constraint requiring the change.
- Decision: Chosen implementation and why it fits; mention rejected option if relevant.
- Consequences: Effect on callers, lock/sequence ordering, edge cases, or tests verified.
```

- Use bullets over narrative prose; do not narrate the diff line by line.
- Name affected subsystems, symbols, failure modes, and exact verified build/test scope.
- Never commit unrelated dirty files in the working tree; stage only files belonging to the logical change (`git commit -m ... -- <paths>` or selective `git add`).

## Commit Body vs. `specs/**/log.md`

| Boundary | Owns | Does NOT Own |
|---|---|---|
| **Commit body** | Code-level rationale: why this function/branch/lock/helper was written this way, caller assumptions, failure paths, verified targets | Spec-level contract history for trivial refactors |
| **`specs/<topic>/log.md`** | Durable ADR decisions at the contract, PE/unix/Metal boundary, ABI/wire format, or lifetime-policy level ([decision rules](documentation_spec_decisions.rules.md)) | Per-commit implementation diffs, file-move logs, or routine bug/cleanup diaries |

When a change meets the [decision threshold](documentation_spec_decisions.rules.md#decision-threshold), record the durable contract decision in `specs/<topic>/log.md` and link or reference it in the commit without copy-pasting the same prose into both places.

## Shell-Safe Commit Messages

When passing multi-line bodies via shell, use single-quoted heredoc `<<'EOF'` so backticks and `$` are not expanded by `zsh`/`bash`:

```sh
git commit -m "$(cat <<'EOF'
<type>(<scope>): <summary>

- Context: ...
- Decision: ...
- Consequences: ...
EOF
)" -- <explicit-paths>
```
