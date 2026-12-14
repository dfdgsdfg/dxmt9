#!/usr/bin/env python3
"""Audit durable Markdown specifications under specs/ for structure and hygiene."""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
SPECS_ROOT = REPO_ROOT / "specs"
ALLOWED_FILENAMES = {
    "README.md",
    "index.md",
    "gap.md",
    "log.md",
    "requirements.md",
    "spec.md",
    "gap_d3d9.md",
    "gap_d3d9_wine_test.md",
}
ALLOWED_FRONTMATTER_TYPES = {
    "Spec",
    "Spec Requirements",
    "Spec Gap",
    "Spec Log",
    "Spec Index",
    "Spec Gap Index",
}
REQUIRED_FRONTMATTER_KEYS = {"type", "title", "description", "tags"}
REQUIRED_ADR_FIELDS = ("Context", "Decision", "Consequences")
MAX_GAP_ROW_CHARS = 500
CLOSED_GAP_STATUSES = {
    "done",
    "closed",
    "resolved",
    "complete",
    "completed",
    "implemented",
}

FENCED_CODE_RE = re.compile(r"```.*?```", re.DOTALL)
MD_LINK_RE = re.compile(r"\[[^\]]*\]\(([^)]+)\)")
FM_LINE_RE = re.compile(r"^([A-Za-z0-9_-]+):\s*(.*)$")
ADR_H2_RE = re.compile(r"^## \[(\d{4}-\d{2}-\d{2})\] decision \| \S+.*$")
ADR_FIELD_RE = re.compile(r"^- ([A-Za-z][A-Za-z ]*):\s*(.*)$")
ANY_TOP_BULLET_RE = re.compile(r"^[-*]\s+")
TABLE_SEP_RE = re.compile(r"^\|[\s|:-]+\|$")


def is_local_plan(path: Path) -> bool:
    return path.name == "plan.md" or path.name.endswith(".plan.md")


def _strip_frontmatter_lines(text: str) -> tuple[list[str], int]:
    """Return body lines and 1-based starting line number after YAML frontmatter."""
    lines = text.splitlines()
    if not lines or lines[0] != "---":
        return lines, 1
    for idx in range(1, len(lines)):
        if lines[idx] == "---":
            return lines[idx + 1 :], idx + 2
    return lines, 1


def _mask_fenced_code_preserving_lines(text: str) -> str:
    return FENCED_CODE_RE.sub(lambda m: "\n" * m.group(0).count("\n"), text)


def _split_table_row(line: str) -> list[str]:
    trimmed = line.strip()
    if trimmed.startswith("|"):
        trimmed = trimmed[1:]
    if trimmed.endswith("|"):
        trimmed = trimmed[:-1]
    return [cell.strip() for cell in trimmed.split("|")]


def audit_tracked_plans() -> list[str]:
    if not (REPO_ROOT / ".git").exists():
        return []
    try:
        tracked = subprocess.check_output(
            ["git", "ls-files", "specs"],
            cwd=REPO_ROOT,
            text=True,
            stderr=subprocess.DEVNULL,
        ).splitlines()
    except (OSError, subprocess.SubprocessError):
        return []
    return [
        f"{rel}: local implementation plan must not be tracked by git"
        for rel in tracked
        if is_local_plan(Path(rel))
    ]


def audit_log_file(rel: str, text: str) -> list[str]:
    errors: list[str] = []
    masked = _mask_fenced_code_preserving_lines(text)
    body_lines, start_lineno = _strip_frontmatter_lines(masked)

    entries: list[tuple[int, str, list[tuple[int, str]]]] = []
    current: tuple[int, str, list[tuple[int, str]]] | None = None

    for offset, line in enumerate(body_lines):
        lineno = start_lineno + offset
        if line.startswith("## "):
            if current is not None:
                entries.append(current)
            current = (lineno, line, [])
            continue
        if current is None:
            if ANY_TOP_BULLET_RE.match(line):
                errors.append(
                    f"{rel}:{lineno}: stray bullet outside '## [YYYY-MM-DD] decision | ...' entry"
                )
        else:
            current[2].append((lineno, line))

    if current is not None:
        entries.append(current)

    prev_date: str | None = None
    for lineno, heading, lines in entries:
        match = ADR_H2_RE.match(heading)
        if not match:
            errors.append(
                f"{rel}:{lineno}: ADR heading must match '## [YYYY-MM-DD] decision | <title>', got '{heading}'"
            )
            continue
        date = match.group(1)
        if prev_date is not None and date < prev_date:
            errors.append(
                f"{rel}:{lineno}: ADR entry date {date} precedes earlier {prev_date} (newest must be at bottom)"
            )
        prev_date = date

        found_fields: dict[str, str] = {}
        for _, item_line in lines:
            field_match = ADR_FIELD_RE.match(item_line)
            if field_match:
                found_fields[field_match.group(1).strip()] = field_match.group(2).strip()

        for required in REQUIRED_ADR_FIELDS:
            val = found_fields.get(required)
            if not val:
                errors.append(
                    f"{rel}:{lineno}: ADR entry missing non-empty '- {required}:' field"
                )

    return errors


def audit_gap_file(rel: str, text: str) -> list[str]:
    if rel == "specs/tests/gap_d3d9_wine_test.md":
        return []

    warnings: list[str] = []
    masked = _mask_fenced_code_preserving_lines(text)
    body_lines, start_lineno = _strip_frontmatter_lines(masked)
    check_closed_status = rel not in {"specs/gap.md", "specs/d3d9/gap_d3d9.md"}

    status_col: int | None = None
    in_table = False

    for offset, line in enumerate(body_lines):
        lineno = start_lineno + offset
        if not line.startswith("|"):
            in_table = False
            status_col = None
            continue

        if TABLE_SEP_RE.match(line.strip()):
            in_table = True
            continue

        if len(line) > MAX_GAP_ROW_CHARS:
            warnings.append(
                f"{rel}:{lineno}: gap table row exceeds {MAX_GAP_ROW_CHARS} chars ({len(line)} chars)"
            )

        cells = _split_table_row(line)
        if not in_table:
            status_col = next(
                (idx for idx, cell in enumerate(cells) if cell.lower() == "status"),
                None,
            )
            continue

        if check_closed_status and status_col is not None and status_col < len(cells):
            status_val = cells[status_col].strip().lower()
            if status_val.startswith("✅") or status_val in CLOSED_GAP_STATUSES:
                warnings.append(
                    f"{rel}:{lineno}: closed status '{cells[status_col].strip()}' should be removed from active gap tracker"
                )

    return warnings


def audit_spec_file(path: Path, rel: str) -> tuple[list[str], list[str]]:
    errors: list[str] = []
    warnings: list[str] = []

    if path.name not in ALLOWED_FILENAMES:
        errors.append(
            f"{rel}: non-standard spec filename '{path.name}' "
            f"(expected one of {sorted(ALLOWED_FILENAMES)})"
        )

    raw = path.read_bytes()
    if b"\r\n" in raw:
        errors.append(f"{rel}: contains CRLF line endings")

    text = raw.decode("utf-8", errors="replace")
    if any(line.endswith((" ", "\t")) for line in text.splitlines()):
        errors.append(f"{rel}: contains trailing whitespace")

    if "archicture" in text:
        errors.append(f"{rel}: contains legacy typo 'archicture'")

    if rel != "specs/README.md":
        if not text.startswith("---\n"):
            errors.append(f"{rel}: missing YAML frontmatter")
        else:
            end = text.find("\n---\n", 4)
            if end == -1:
                errors.append(f"{rel}: unterminated YAML frontmatter")
            else:
                keys: set[str] = set()
                doc_type: str | None = None
                for line in text[4:end].splitlines():
                    match = FM_LINE_RE.match(line)
                    if not match:
                        continue
                    key = match.group(1)
                    keys.add(key)
                    if key == "type":
                        doc_type = match.group(2).strip().strip('"').strip("'")
                missing = sorted(REQUIRED_FRONTMATTER_KEYS - keys)
                extra = sorted(keys - REQUIRED_FRONTMATTER_KEYS)
                if missing or extra:
                    errors.append(
                        f"{rel}: frontmatter keys mismatch (missing={missing}, extra={extra})"
                    )
                if doc_type not in ALLOWED_FRONTMATTER_TYPES:
                    errors.append(
                        f"{rel}: invalid frontmatter type {doc_type!r} "
                        f"(expected one of {sorted(ALLOWED_FRONTMATTER_TYPES)})"
                    )

    stripped = FENCED_CODE_RE.sub("", text)
    for match in MD_LINK_RE.finditer(stripped):
        raw_target = match.group(1).strip()
        if raw_target.startswith(("http://", "https://", "mailto:", "#", "file://")):
            continue
        target = raw_target.split("#", 1)[0].split(" ", 1)[0]
        if not target:
            continue
        resolved = (path.parent / target).resolve()
        if not resolved.exists():
            errors.append(f"{rel}: broken relative link '{raw_target}'")

    if path.name == "log.md":
        errors.extend(audit_log_file(rel, text))
    elif path.name == "gap.md" or path.name.startswith("gap_"):
        warnings.extend(audit_gap_file(rel, text))

    return errors, warnings


def audit_index_coverage(topic_dirs: list[str]) -> list[str]:
    index_path = SPECS_ROOT / "index.md"
    if not index_path.is_file():
        return ["specs/index.md: missing root spec index"]
    index_text = index_path.read_text(encoding="utf-8", errors="replace")
    return [
        f"specs/index.md: topic directory '{topic}/' is not indexed"
        for topic in topic_dirs
        if f"{topic}/" not in index_text
    ]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--strict-gaps",
        action="store_true",
        help="Promote gap.md row-length and closed-row warnings to failures.",
    )
    args = parser.parse_args(argv)

    if not SPECS_ROOT.is_dir():
        print("specs hygiene audit: missing specs/ directory", file=sys.stderr)
        return 1

    durable_files = sorted(
        path for path in SPECS_ROOT.rglob("*.md") if path.is_file() and not is_local_plan(path)
    )
    topic_dirs = sorted(
        d.relative_to(SPECS_ROOT).as_posix()
        for d in SPECS_ROOT.rglob("*")
        if d.is_dir()
        and any(
            child.is_file() and child.suffix == ".md" and not is_local_plan(child)
            for child in d.iterdir()
        )
    )

    errors: list[str] = []
    warnings: list[str] = []
    errors.extend(audit_tracked_plans())
    for path in durable_files:
        rel = path.relative_to(REPO_ROOT).as_posix()
        file_errors, file_warnings = audit_spec_file(path, rel)
        errors.extend(file_errors)
        warnings.extend(file_warnings)
    errors.extend(audit_index_coverage(topic_dirs))

    for warn in warnings:
        print(f"specs hygiene audit warning: {warn}", file=sys.stderr)

    if args.strict_gaps:
        errors.extend(warnings)

    if errors:
        for err in errors:
            print(f"specs hygiene audit: {err}", file=sys.stderr)
        return 1

    print(
        f"specs hygiene audit ok: {len(durable_files)} files checked, "
        f"{len(topic_dirs)} topic dirs indexed, {len(warnings)} gap warnings"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
