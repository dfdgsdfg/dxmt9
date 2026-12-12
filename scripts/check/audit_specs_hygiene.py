#!/usr/bin/env python3
"""Audit durable Markdown specifications under specs/ for structure and hygiene."""

from __future__ import annotations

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
FENCED_CODE_RE = re.compile(r"```.*?```", re.DOTALL)
MD_LINK_RE = re.compile(r"\[[^\]]*\]\(([^)]+)\)")
FM_LINE_RE = re.compile(r"^([A-Za-z0-9_-]+):\s*(.*)$")


def is_local_plan(path: Path) -> bool:
    return path.name == "plan.md" or path.name.endswith(".plan.md")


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


def audit_spec_file(path: Path, rel: str) -> list[str]:
    errors: list[str] = []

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

    return errors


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


def main() -> int:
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
    errors.extend(audit_tracked_plans())
    for path in durable_files:
        rel = path.relative_to(REPO_ROOT).as_posix()
        errors.extend(audit_spec_file(path, rel))
    errors.extend(audit_index_coverage(topic_dirs))

    if errors:
        for err in errors:
            print(f"specs hygiene audit: {err}", file=sys.stderr)
        return 1

    print(
        f"specs hygiene audit ok: {len(durable_files)} files checked, "
        f"{len(topic_dirs)} topic dirs indexed"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
