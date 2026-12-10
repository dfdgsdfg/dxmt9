#!/usr/bin/env python3
"""Run clang-tidy on changed or specified C, C++, and Objective-C++ files."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
TIDY_EXTS = {".c", ".cpp", ".mm"}


def is_pe_only(rel: str) -> bool:
    if rel.startswith("src/d3d9/d3d9_pe_") and rel.endswith(".cpp"):
        return True
    if rel.startswith("src/win32/") and rel.endswith(".cpp"):
        return True
    if (
        rel.startswith("src/winemetal/")
        and not rel.startswith("src/winemetal/unix/")
        and Path(rel).suffix in {".c", ".cpp"}
    ):
        return True
    return False


def find_darwin_clang_tidy() -> str | None:
    env_tool = os.environ.get("DXMT9_CLANG_TIDY")
    if env_tool and os.access(env_tool, os.X_OK):
        return env_tool
    for candidate in (
        "/opt/homebrew/opt/llvm/bin/clang-tidy",
        "/opt/homebrew/opt/llvm@23/bin/clang-tidy",
    ):
        if os.access(candidate, os.X_OK):
            return candidate
    return shutil.which("clang-tidy")


def find_mingw_clang_tidy() -> tuple[str | None, Path | None]:
    env_tool = os.environ.get("DXMT9_MINGW_CLANG_TIDY")
    if env_tool and os.access(env_tool, os.X_OK):
        tool_path = Path(env_tool).resolve()
        return str(tool_path), tool_path.parent.parent

    roots: list[Path] = []
    if os.environ.get("LLVM_MINGW_ROOT"):
        roots.append(Path(os.environ["LLVM_MINGW_ROOT"]))
    roots.append(Path.home() / "opt" / "llvm-mingw")
    roots.append(Path("/opt/llvm-mingw"))
    for root in roots:
        candidate = root / "bin" / "clang-tidy"
        if os.access(candidate, os.X_OK):
            return str(candidate), root
    return None, None


def load_compile_db_files(build_dir: Path) -> set[Path]:
    db_path = build_dir / "compile_commands.json"
    if not db_path.exists():
        return set()
    entries = json.loads(db_path.read_text(encoding="utf-8"))
    files: set[Path] = set()
    for entry in entries:
        raw_file = entry.get("file")
        raw_dir = entry.get("directory")
        if not raw_file:
            continue
        file_path = Path(raw_file)
        if not file_path.is_absolute() and raw_dir:
            file_path = Path(raw_dir) / file_path
        files.add(file_path.resolve())
    return files


def collect_changed_files(base: str) -> list[str]:
    result = subprocess.run(
        ["git", "diff", "--name-only", "--diff-filter=ACMR", base, "--"],
        cwd=REPO_ROOT,
        text=True,
        capture_output=True,
        check=True,
    )
    paths = [line.strip() for line in result.stdout.splitlines() if line.strip()]
    if base == "HEAD":
        untracked = subprocess.run(
            ["git", "ls-files", "--others", "--exclude-standard"],
            cwd=REPO_ROOT,
            text=True,
            capture_output=True,
            check=True,
        )
        paths.extend(
            line.strip() for line in untracked.stdout.splitlines() if line.strip()
        )
    seen: set[str] = set()
    filtered: list[str] = []
    for rel in paths:
        if rel in seen:
            continue
        seen.add(rel)
        if Path(rel).suffix in TIDY_EXTS and (REPO_ROOT / rel).is_file():
            filtered.append(rel)
    return filtered


def run_tidy(cmd: list[str], dry_run: bool) -> int:
    if dry_run:
        print("+", " ".join(cmd))
        return 0
    proc = subprocess.run(cmd, cwd=REPO_ROOT, check=False)
    return proc.returncode


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Run clang-tidy across changed or specified dxmt9 sources."
    )
    parser.add_argument(
        "--base",
        default="HEAD",
        help="Git diff base ref when --files is omitted (default: HEAD).",
    )
    parser.add_argument(
        "--files",
        nargs="*",
        help="Explicit C/C++/ObjC++ source paths relative to repo root.",
    )
    parser.add_argument(
        "--darwin-build",
        default="build",
        help="Darwin Meson build directory (default: build).",
    )
    parser.add_argument(
        "--pe-build",
        default="build-win32-x64-builtin",
        help="Windows PE Meson build directory (default: build-win32-x64-builtin).",
    )
    parser.add_argument(
        "--warnings-as-errors",
        action="store_true",
        help="Fail when clang-tidy emits any warning.",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Print resolved clang-tidy commands without running them.",
    )
    args = parser.parse_args()

    candidates = (
        [p for p in args.files if Path(p).suffix in TIDY_EXTS]
        if args.files is not None
        else collect_changed_files(args.base)
    )
    if not candidates:
        print("clang-tidy diff: no matching C/C++/ObjC++ files to check.")
        return 0

    darwin_dir = (REPO_ROOT / args.darwin_build).resolve()
    pe_dir = (REPO_ROOT / args.pe_build).resolve()
    darwin_db = load_compile_db_files(darwin_dir)
    pe_db = load_compile_db_files(pe_dir)

    darwin_files: list[str] = []
    pe_files: list[str] = []
    for rel in candidates:
        abs_path = (REPO_ROOT / rel).resolve()
        if is_pe_only(rel):
            if abs_path in pe_db:
                pe_files.append(rel)
            else:
                print(
                    f"clang-tidy diff: skipping {rel} (not in {args.pe_build}/compile_commands.json)"
                )
        else:
            if abs_path in darwin_db:
                darwin_files.append(rel)
            elif abs_path in pe_db:
                pe_files.append(rel)
            else:
                print(
                    f"clang-tidy diff: skipping {rel} (not in {args.darwin_build}/compile_commands.json)"
                )

    exit_code = 0
    if darwin_files:
        darwin_tool = find_darwin_clang_tidy()
        if not darwin_tool:
            print(
                "clang-tidy diff: Darwin clang-tidy not found (install llvm or set DXMT9_CLANG_TIDY)",
                file=sys.stderr,
            )
            return 1
        cmd = [darwin_tool, "-p", str(darwin_dir)]
        if args.warnings_as_errors:
            cmd.append("--warnings-as-errors=*")
        cmd.extend(darwin_files)
        rc = run_tidy(cmd, args.dry_run)
        if rc != 0:
            exit_code = rc

    if pe_files:
        mingw_tool, mingw_root = find_mingw_clang_tidy()
        if not mingw_tool or not mingw_root:
            print(
                "clang-tidy diff: llvm-mingw clang-tidy not found (set DXMT9_MINGW_CLANG_TIDY or LLVM_MINGW_ROOT)",
                file=sys.stderr,
            )
            return 1
        sysroot = mingw_root / "x86_64-w64-mingw32"
        for rel in pe_files:
            cmd = [
                mingw_tool,
                "-p",
                str(pe_dir),
                "--extra-arg-before=--target=x86_64-w64-mingw32",
                f"--extra-arg-before=--sysroot={sysroot}",
            ]
            if Path(rel).suffix == ".cpp":
                cmd.append("--extra-arg=-stdlib=libc++")
            if args.warnings_as_errors:
                cmd.append("--warnings-as-errors=*")
            cmd.append(rel)
            rc = run_tidy(cmd, args.dry_run)
            if rc != 0:
                exit_code = rc

    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
