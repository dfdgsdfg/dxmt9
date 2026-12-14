#!/usr/bin/env python3
"""Audit C, C++, and Objective-C++ files against the repository .clang-format."""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
BASELINE_STYLE_ROOTS = (
    "include",
    "src",
    "tests",
    "tools",
    "benchmarks",
    "experiments/apps",
    "experiments/shims",
)
SOURCE_EXTS = {".c", ".h", ".cpp", ".hpp", ".mm", ".m"}
BATCH_SIZE = 200
DRIFT_RE = re.compile(r"^([^\s:]+):\d+:\d+: error: code should be clang-formatted", re.M)


def collect_source_files() -> list[Path]:
    files: list[Path] = []
    for root in BASELINE_STYLE_ROOTS:
        root_dir = REPO_ROOT / root
        if not root_dir.exists():
            continue
        for candidate in sorted(root_dir.rglob("*")):
            if (
                candidate.is_file()
                and candidate.suffix in SOURCE_EXTS
                and ".generated." not in candidate.name
            ):
                files.append(candidate)
    return files


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--clang-format", default=shutil.which("clang-format") or "clang-format")
    args = parser.parse_args()

    clang_format = shutil.which(args.clang_format) or args.clang_format
    if not clang_format or not Path(clang_format).exists():
        print(f"clang-format audit: clang-format binary not found: {args.clang_format}", file=sys.stderr)
        return 1

    files = collect_source_files()
    drifted: list[str] = []
    for i in range(0, len(files), BATCH_SIZE):
        batch = [p.relative_to(REPO_ROOT).as_posix() for p in files[i : i + BATCH_SIZE]]
        res = subprocess.run(
            [clang_format, "--dry-run", "--Werror", *batch],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        if res.returncode != 0:
            found = sorted(set(DRIFT_RE.findall(res.stderr)))
            if found:
                drifted.extend(found)
            else:
                print(res.stderr, file=sys.stderr)
                return res.returncode

    if drifted:
        for rel in sorted(set(drifted)):
            print(f"clang-format audit: {rel}: code should be clang-formatted", file=sys.stderr)
        return 1

    print(f"clang-format audit ok: {len(files)} files checked")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
