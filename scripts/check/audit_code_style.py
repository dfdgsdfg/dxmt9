#!/usr/bin/env python3
"""Audit C, C++, and Objective-C++ baseline style and boundary hygiene."""

from __future__ import annotations

import re
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
SOURCE_ROOTS = ("include", "src")
SOURCE_EXTS = {".c", ".h", ".cpp", ".hpp", ".mm", ".m"}
HEADER_EXTS = {".h", ".hpp"}
CPP_EXTS = {".cpp", ".hpp", ".mm"}

# Grandfathered existing violations; no new files may be added to these sets.
LEGACY_TAB_FILES: set[str] = set()
LEGACY_NO_PRAGMA_ONCE: set[str] = set()
LEGACY_RESERVED_GUARD: set[str] = set()
LEGACY_C_INCLUDES_HPP = {
    "src/winemetal/main.c",
}

RESERVED_GUARD_RE = re.compile(r"^\s*#ifndef\s+(_[A-Z0-9_]+_H(?:PP)?)\b", re.M)
USING_NS_STD_RE = re.compile(r"^\s*using\s+namespace\s+std\s*;", re.M)
APPLE_IMPORT_RE = re.compile(
    r"^\s*#(?:import\b|include\s*<(?:Metal|Foundation|QuartzCore|AppKit|CoreGraphics|objc)/)",
    re.M,
)
UNIX_MEMPTR_RE = re.compile(r"\bWMT(?:Const)?MemoryPointer\b|\.get(?:_accessible_or_null)?\s*\(")
C_INC_HPP_RE = re.compile(r'^\s*#include\s+"[^"]+\.hpp"', re.M)
PE_FORBIDDEN_INCLUDE_RE = re.compile(
    r'^\s*#include\s+"(?:[^"]*/)?(?:provider|core|bridge)/'
    r'|^\s*#include\s+"(?:\.\./)+dxmt9/'
    r'|^\s*#include\s+"dxmt9/(?:metal|resources|shader|pipeline|present|perf|tracing|observations)/',
    re.M,
)
UTIL_FORBIDDEN_INCLUDE_RE = re.compile(
    r'^\s*#include\s+"(?:dxmt9|d3d9|winemetal)/'
    r'|^\s*#include\s+"(?:\.\./){2,}',
    re.M,
)


def is_pe_side(rel: str) -> bool:
    if rel.startswith("src/d3d9/") or rel.startswith("src/win32/"):
        return True
    if rel.startswith("src/winemetal/") and not rel.startswith("src/winemetal/unix/"):
        return True
    return False


def audit_file(path: Path, rel: str) -> list[str]:
    errors: list[str] = []
    raw = path.read_bytes()
    if b"\r\n" in raw:
        errors.append(f"{rel}: contains CRLF line endings")

    text = raw.decode("utf-8", errors="replace")
    lines = text.splitlines()

    if any(line.endswith((" ", "\t")) for line in lines):
        errors.append(f"{rel}: contains trailing whitespace")

    if "\t" in text and rel not in LEGACY_TAB_FILES:
        errors.append(f"{rel}: contains tab characters (use 2 spaces)")

    if path.suffix in HEADER_EXTS and not rel.endswith(".inc.hpp"):
        head = "\n".join(lines[:30])
        if "#pragma once" not in head and rel not in LEGACY_NO_PRAGMA_ONCE:
            errors.append(f"{rel}: header missing '#pragma once' in first 30 lines")
        guard_match = RESERVED_GUARD_RE.search(head)
        if guard_match and rel not in LEGACY_RESERVED_GUARD:
            guard_name = guard_match.group(1)
            if re.search(rf"^\s*#define\s+{re.escape(guard_name)}\b", head, re.M):
                errors.append(f"{rel}: uses reserved underscore include guard '{guard_name}'")

    if path.suffix == ".c":
        if C_INC_HPP_RE.search(text) and rel not in LEGACY_C_INCLUDES_HPP:
            errors.append(f"{rel}: C source includes a '.hpp' header")

    if path.suffix in CPP_EXTS:
        if USING_NS_STD_RE.search(text):
            errors.append(f"{rel}: uses 'using namespace std;'")

    if is_pe_side(rel) and APPLE_IMPORT_RE.search(text):
        errors.append(f"{rel}: PE-side code must not include/import Apple or Metal frameworks")

    if rel.startswith("src/winemetal/unix/") and UNIX_MEMPTR_RE.search(text):
        errors.append(
            f"{rel}: unix-side winemetal must not reference or dereference WMTMemoryPointer"
        )

    if rel.startswith("src/dxmt9/shader/"):
        if path.suffix in {".mm", ".m"}:
            errors.append(
                f"{rel}: pure-C++ shader domain must not contain Objective-C++ (.mm/.m) sources"
            )
        if APPLE_IMPORT_RE.search(text):
            errors.append(
                f"{rel}: pure-C++ shader domain must not include/import Apple or Metal frameworks"
            )

    if rel.startswith("src/d3d9/pe/") and PE_FORBIDDEN_INCLUDE_RE.search(text):
        errors.append(
            f"{rel}: PE-side code must not include unix provider, core, bridge, or dxmt9 runtime headers"
        )

    if rel.startswith("src/util/") and UTIL_FORBIDDEN_INCLUDE_RE.search(text):
        errors.append(
            f"{rel}: bottom-layer util code must not include dxmt9, d3d9, or winemetal headers"
        )

    return errors


def main() -> int:
    files: list[Path] = []
    for root in SOURCE_ROOTS:
        root_dir = REPO_ROOT / root
        if not root_dir.exists():
            continue
        for candidate in sorted(root_dir.rglob("*")):
            if candidate.is_file() and candidate.suffix in SOURCE_EXTS:
                files.append(candidate)

    all_errors: list[str] = []
    for file_path in files:
        rel = file_path.relative_to(REPO_ROOT).as_posix()
        all_errors.extend(audit_file(file_path, rel))

    if all_errors:
        for err in all_errors:
            print(f"code style audit: {err}", file=sys.stderr)
        return 1

    print(f"code style audit ok: {len(files)} files checked")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
